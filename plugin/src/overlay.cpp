#include "overlay.h"
#include "cover_panel.h"
#include "frame.h"
#include "loadscreen.h"
#include "sampler.h"
#include "startup_estimate.h"
#include "startup_exit.h"
#include "shader_log.h"
#include "shader_capture.h"
#include "shader_card.h"
#include "startup_art.h"
#include "state.h"

#include <deque>
#include <wincodec.h>

// Status box drawn with GDI from its own thread: splash, then a child window, then the game's frames (frame.cpp).

namespace
{
	constexpr auto ClassName = L"SkyLineWindow";
	constexpr UINT TickMs = 100;
	UINT_PTR       timer = 0;  // thread timer: ticks (and samples) before the window exists too
	bool           hooked = false;
	bool           presenting = false;

	Overlay::Settings settings;
	HWND              window = nullptr;
	HWND              splash = nullptr;
	bool              splashFocused = false;  // the splash had the foreground at some point
	HICON             logo = nullptr;
	HBITMAP           picture = nullptr;  // the splash image at its drawn size, else the logo is shown
	SIZE              pictureSize{};
	const std::uint32_t* picturePixels = nullptr;  // premultiplied, owned by picture
	bool                 pictureAlpha = false;     // has transparent pixels, the splash is a layered window then
	HWND              game = nullptr;
	HWND              gameCover = nullptr;
	HWINEVENTHOOK     showHook = nullptr;
	std::vector<std::uint32_t> sourcePixels;
	UINT              sourceWidth = 0, sourceHeight = 0;
	std::vector<std::uint32_t> coverPixels;
	UINT              coverWidth = 0, coverHeight = 0;
	std::optional<std::filesystem::path> attemptedCoverPath;
	HBITMAP           coverBitmap = nullptr;
	RECT              coverRect{};
	CoverPanel::Geometry coverLayout;
	CoverPanel::Renderer coverPanel;
	bool              nativeShaderArea = false;
	Startup::ShaderCapture shaderCapture;
	enum class ShaderView { Inactive, Capture, Aperture, Deferred };
	ShaderView shaderView = ShaderView::Inactive;
	Startup::NativeStage shaderViewStage = Startup::NativeStage::Inactive;
	HRGN shaderAperture = nullptr;
	SIZE shaderClientSize{};
	bool shaderApertureDirty = false;
	double shaderPollAt = 0;
	Startup::ShaderCardWatch shaderCardWatch{};
	bool              coverLogged = false;
	RECT              gameRect{};
	HFONT             headFont = nullptr;
	HFONT             detailFont = nullptr;
	int               scalePct = 100;
	int               width = 0;  // only grows, so the box does not jump with every file name
	std::wstring      head;
	std::wstring      detail;
	bool              closing = false;
	bool              startupTimedOut = false;
	Startup::MenuWait menuWait;
	double            readyAt = 0;
	double            windowAt = 0;  // when the game window appeared, the splash bar ends there and the game bar starts
	Startup::ShaderStartup shaderStartup;
	Startup::ShaderLog shaderLog;

	// Заставка: плагины SKSE, запуск движка, сканирование файлов вне архивов.
	Startup::Estimate<3> splashEstimate;
	// Окно игры: запуск движка, плагины, подготовка игровых данных, подготовка главного меню.
	Startup::Estimate<4> gameEstimate;
	constexpr double FinishSeconds = 0.5;  // a bar fills up from where it is once its part is done
	double           splashFrom = 0;
	std::uint32_t    scanFiles = 0;    // loose files listed before the game window
	double           closeFrom = 0;

	Sampler::Thread mainSampler;
	Sampler::Thread dataSampler;

	// The last few samples per thread, the label shown is the most frequent one (stable at 10 samples/s).
	struct Busy
	{
		std::string recent[5];
		std::size_t next = 0;
		std::string shown;
		std::string logged;
		double      since = 0;

		void Add(std::string a_s)
		{
			recent[next++ % std::size(recent)] = std::move(a_s);
			std::string best;
			int         bestCount = 0;
			for (const auto& r : recent) {
				const auto c = std::ranges::count(recent, r);
				if (!r.empty() && c > bestCount) {
					best = r;
					bestCount = static_cast<int>(c);
				}
			}
			if (best != shown) {
				shown = best;
				since = Status::Uptime();
			}
		}

		// Timeline in the log: each label that held for at least a second.
		void Log(std::string_view a_thread)
		{
			if (!shown.empty() && shown != logged && Status::Uptime() - since >= 1.0) {
				logged = shown;
				logger::info("[{:6.1f} s] {} thread busy in: {}", since, a_thread, shown);
			}
		}

		bool IsPlugin() const { return !shown.empty() && shown != "game code" && shown != "SKSE" && shown != "system code"; }
	};
	Busy mainBusy;
	Busy dataBusy;

	// Sampled time per module on one thread, logged at the end.
	struct ThreadTime
	{
		std::vector<std::pair<std::string, double>> modules;
		double                                      from = -1;
		double                                      to = 0;

		void Add(const std::string& a_label, double a_now, double a_seconds)
		{
			if (from < 0) {
				from = a_now;
			}
			to = a_now;
			const auto& name = a_label.empty() ? "not sampled"s : a_label;
			auto        it = std::ranges::find(modules, name, &std::pair<std::string, double>::first);
			if (it == modules.end()) {
				modules.emplace_back(name, a_seconds);
			} else {
				it->second += a_seconds;
			}
		}

		void Log(std::string_view a_what)
		{
			if (from < 0) {
				return;
			}
			std::ranges::sort(modules, std::greater{}, &std::pair<std::string, double>::second);
			std::string list;
			double      rest = 0;
			for (std::size_t i = 0; i < modules.size(); ++i) {
				if (i < 8 && modules[i].second >= 0.1) {
					list += std::format("{}{} {:.1f} s", list.empty() ? "" : ", ", modules[i].first, modules[i].second);
				} else {
					rest += modules[i].second;
				}
			}
			if (rest >= 0.1) {
				list += std::format(", others {:.1f} s", rest);
			}
			logger::info("  {} ({:.1f}-{:.1f} s): {}", a_what, from, to, list);
		}
	};
	ThreadTime mainTime;
	ThreadTime dataTime;
	ThreadTime handlerTime;
	double     sampledAt = 0;

	// The activity with the most file opens in the last second. The shown one stays until another has twice its rate.
	std::string shownOwner, shownNoun;
	const Status::Activity* PickActivity(const std::vector<Status::Activity>& a_list, double a_now)
	{
		const Status::Activity* best = nullptr;
		const Status::Activity* shown = nullptr;
		for (const auto& a : a_list) {
			if (a.Rate(a_now) && (!best || a.Rate(a_now) > best->Rate(a_now))) {
				best = &a;
			}
			if (a.owner == shownOwner && a.noun == shownNoun && a.Rate(a_now)) {
				shown = &a;
			}
		}
		if (shown && best->Rate(a_now) < 2 * shown->Rate(a_now)) {
			best = shown;
		}
		if (best) {
			shownOwner = best->owner;
			shownNoun = best->noun;
		}
		return best;
	}

	bool StbMenuReady()
	{
		// Ищем необязательный экспорт только после kDataLoaded и открытия главного меню.
		using Query = std::uint32_t (*)() noexcept;
		static const auto query = [] {
			const auto stb = GetModuleHandleW(L"STB.dll");
			return stb ? reinterpret_cast<Query>(GetProcAddress(stb, "STB_GetStartupMenuState")) : nullptr;
		}();
		return !query || query() == 1;
	}

	void UpdateEstimate(double a_now, double a_pluginAt, double a_pluginDone, double a_scanDone)
	{
		if (!windowAt) {
			const int stage = !Status::postLoad ? 0 : !Status::scanStart ? 1 : 2;
			splashEstimate.Update(stage, a_now, stage == 2 ? a_scanDone : -1);
		} else {
			const bool loading = a_now - a_pluginAt < 2.0;
			const int  stage = !Status::dataThread ? 0 : Status::dataLoaded ? 3 : loading ? 1 : 2;
			gameEstimate.Update(stage, a_now, stage == 1 ? a_pluginDone : -1);
		}
	}

	std::wstring Wide(std::string_view a_s) { return SKSE::stl::utf8_to_utf16(a_s).value_or(L"?"s); }

	std::string_view LocalizedNoun(std::string_view a_noun)
	{
		static constexpr std::pair<std::string_view, std::string_view> labels[] = {
			{ "scripts", "скрипты" }, { "animations", "анимации" }, { "models", "модели" },
			{ "textures", "текстуры" }, { "quest start lists", "списки запуска квестов" }, { "strings", "строки" },
			{ "morphs", "морфы" }, { "LOD settings", "настройки LOD" }, { "archives", "архивы" },
			{ "interface files", "файлы интерфейса" }, { "sounds", "звуки" }, { "config files", "файлы конфигурации" }
		};
		for (const auto& [noun, label] : labels) {
			if (noun == a_noun) {
				return label;
			}
		}
		return "файлы";
	}

	void ComposeText()
	{
		const double t = closing ? readyAt : Status::Uptime();
		const double normalTime = shaderStartup.Elapsed(t);
		std::string d = std::format("{:.0f} с", normalTime);
		if (closing) {
			if (startupTimedOut) {
				head = menuWait.since >= 0 ? L"Истекло время ожидания меню STB" : L"Истекло время ожидания главного меню";
			} else {
				head = Wide(std::format("Запуск завершён за {:.1f} с", normalTime));
			}
			detail = Wide(d);
			return;
		}
		if (shaderStartup.Waiting()) {
			head = L"Компиляция шейдеров";
			detail = Wide(d);
			return;  // Обычный прогресс и прогноз не меняются, пока CS блокирует загрузку.
		}
		std::string h;

		std::string plugin, reopened, library, file, folder;
		std::vector<Status::Activity> activities;
		std::uint32_t index = 0;
		double        pluginAt = 0, reopenedAt = 0, libraryAt = 0, fileAt = 0, folderAt = 0, scan = 0;
		{
			std::scoped_lock l{ Status::shared.lock };
			plugin = Status::shared.plugin;
			index = Status::shared.pluginIndex;
			pluginAt = Status::shared.pluginAt;
			reopened = Status::shared.reopened;
			reopenedAt = Status::shared.reopenedAt;
			library = Status::shared.library;
			libraryAt = Status::shared.libraryAt;
			file = Status::shared.file;
			fileAt = Status::shared.fileAt;
			folder = Status::shared.folder;
			folderAt = Status::shared.folderAt;
			scan = Status::ScanEstimate();
			activities = Status::shared.activities;
		}
		const bool scanning = !folder.empty() && t - folderAt < 1.5;
		const auto files = Status::looseFiles.load();
		const double pluginDone = Startup::CountProgress(index, Status::last.plugins);
		const double looseDone = std::max(scan, Startup::CountProgress(files, Status::last.files));
		UpdateEstimate(normalTime, pluginAt > 0 ? normalTime - (t - pluginAt) : 0, pluginDone, looseDone);
		if (const auto forecast = Startup::Total(normalTime, splashEstimate, gameEstimate)) {
			d += std::format(" / ≈{:.0f} с", *forecast);
		}
		const bool loading = Status::dataThread != 0;
		const bool setup = loading && t - pluginAt >= 2.0;

		// Game data setup and main menu preparation: files being opened by kind and owner, else a plugin running.
		const auto* activity = loading && !Status::mainMenu ? PickActivity(activities, t) : nullptr;
		std::string doing;
		if (activity) {
			doing = std::format("загружаются {}", LocalizedNoun(activity->noun));
			if (!activity->owner.empty()) {
				doing += " (" + activity->owner + ")";
			}
		} else if (dataBusy.IsPlugin()) {
			doing = dataBusy.shown;
		} else if (mainBusy.IsPlugin()) {
			doing = mainBusy.shown;
		}

		if (!Status::postLoad) {
			if (!library.empty() && t - libraryAt < 1.5) {
				h = "Загрузка плагина SKSE: " + library;
			} else if (mainBusy.IsPlugin()) {
				h = "Запуск плагина SKSE: " + mainBusy.shown;
			} else {
				h = "Загрузка плагинов SKSE";
			}
		} else if (!Status::dataLoaded && !loading && index && t - pluginAt < 1.0) {
			h = std::format("Проверка файла плагина {}: {}", index, plugin);
		} else if (!Status::dataLoaded && !loading && scanning) {
			h = "Сканирование файлов вне архивов: " + folder;
		} else if (!Status::dataLoaded && !loading) {
			h = mainBusy.IsPlugin() ? "Запуск движка: " + mainBusy.shown : "Запуск движка"s;
		} else if (!Status::dataLoaded) {
			if (setup) {
				if (doing.empty() && !reopened.empty() && t - reopenedAt < 1.5) {
					doing = reopened;
				}
				h = doing.empty() ? "Подготовка игровых данных"s : "Подготовка игровых данных: " + doing;
			} else if (pluginDone >= 0) {
				h = std::format("Загрузка плагина {}/~{}: {}", index, Status::last.plugins, plugin);
			} else {
				h = std::format("Загрузка плагина {}: {}", index, plugin);
			}
		} else if (!Status::mainMenu) {
			h = doing.empty() ? "Подготовка главного меню"s : "Подготовка главного меню: " + doing;
		} else {
			h = menuWait.since >= 0 ? "Ожидание готовности меню STB" : "Завершение запуска";
		}

		if (scanning && Status::last.files && files <= Status::last.files) {
			d += std::format(" · файлы вне архивов: {}/~{}", files, Status::last.files);
		} else if (scanning) {
			d += std::format(" · файлы вне архивов: {}", files);
		}
		if (activity && (Status::dataLoaded || setup)) {
			d += std::format(" · {}: {}", LocalizedNoun(activity->noun), activity->count);
		}
		if (!file.empty() && t - fileAt < 1.5) {
			d += " · файл: " + file;
		}
		head = Wide(h);
		detail = Wide(d);
	}

	int Px(int a_v) { return a_v * scalePct / 100; }

	constexpr COLORREF Track = RGB(72, 72, 78);
	constexpr int      MarginPx = 16;  // at 96 dpi

	int BarHeight() { return std::max(1, Px(settings.barHeight)); }
	int Pad() { return settings.barOnly ? 0 : Px(10); }

	// Splash bar until the game window, game bar from there to the main menu, each from its stage estimate.
	// After startup with bLoadingScreens: the overlay thread stays and only draws during loads.
	bool   idle = false;
	double loadValue = 0;  // the bar during a load, never moving back

	double Progress(bool a_splash)
	{
		if (idle) {
			return loadValue;
		}
		const double t = Status::Uptime();
		const auto   finish = [&](double a_from, double a_at) { return std::min(1.0, a_from + (1.0 - a_from) * (t - a_at) / FinishSeconds); };
		if (a_splash && windowAt) {
			return finish(splashFrom, windowAt);
		}
		if (!a_splash && closing) {
			return finish(closeFrom, readyAt);
		}
		return std::clamp(a_splash ? splashEstimate.value : gameEstimate.value, 0.0, 0.99);
	}

	SIZE Measure(HFONT a_font, const std::wstring& a_text)
	{
		const auto dc = GetDC(window);
		const auto old = SelectObject(dc, a_font);
		RECT       r{ 0, 0, 0, 0 };
		DrawTextW(dc, a_text.c_str(), static_cast<int>(a_text.size()), &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(dc, old);
		ReleaseDC(window, dc);
		return { r.right, r.bottom };
	}

	// With bBarOnly the status is the bar alone.
	int StatusHeight()
	{
		if (settings.barOnly) {
			return BarHeight();
		}
		const int second = settings.showDetail ? Measure(detailFont, detail).cy + Px(2) : 0;
		return Measure(headFont, head).cy + second + 2 * Pad() + BarHeight();
	}

	SIZE BoxSize()
	{
		RECT area{};
		GetClientRect(game, &area);  // child window: client coordinates
		const int pad = Pad();
		if (!settings.barLength) {
			return { std::max<int>(Px(100), area.right - area.left - 2 * Px(MarginPx)), StatusHeight() };
		}
		if (settings.barOnly) {
			return { Px(settings.barLength), StatusHeight() };
		}
		const auto h1 = Measure(headFont, head);
		const auto h2 = settings.showDetail ? Measure(detailFont, detail) : SIZE{};
		const int  maxWidth = std::max<int>(Px(200), (area.right - area.left) * 3 / 4);
		width = std::min(std::max<int>({ width, h1.cx + 2 * pad, h2.cx + 2 * pad, Px(settings.barLength) + 2 * pad }), maxWidth);
		return { width, StatusHeight() };
	}

	Frame::Spot Where() { return { settings.anchor, { Px(settings.offset.x), Px(settings.offset.y) }, Px(MarginPx) }; }

	void Layout()
	{
		if (!window || !game) {
			return;
		}
		RECT area{};
		GetClientRect(game, &area);
		const auto size = BoxSize();
		const auto at = Frame::Place({ area.right - area.left, area.bottom - area.top }, size, Where());
		SetWindowPos(window, nullptr, area.left + at.x, area.top + at.y, size.cx, size.cy, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
	}

	void Fill(HDC a_dc, const RECT& a_rc, COLORREF a_color)
	{
		const auto brush = CreateSolidBrush(a_color);
		FillRect(a_dc, &a_rc, brush);
		DeleteObject(brush);
	}

	// Top-down 32-bit DIB section, its pixels in a_bits.
	HBITMAP CreateDib(int a_width, int a_height, void*& a_bits)
	{
		BITMAPINFO bi{};
		bi.bmiHeader = { sizeof(bi.bmiHeader), a_width, -a_height, 1, 32, BI_RGB };
		return CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &a_bits, nullptr, 0);
	}

	// The two status lines inside rc. a_mask draws all white for the alpha pass, a_shadow adds a drop shadow.
	// The box lines keep to its anchor side like the bar, the splash lines stay left.
	void DrawLines(HDC mem, const RECT& rc, bool a_mask, bool a_shadow, bool a_splash = false)
	{
		if (settings.barOnly) {
			return;
		}
		SetBkMode(mem, TRANSPARENT);
		const int  pad = Pad();
		const int  shadow = std::max(1, Px(1));
		const auto h1 = Measure(headFont, head);
		const RECT r1{ rc.left + pad, rc.top + pad, rc.right - pad, rc.top + pad + h1.cy };
		const RECT r2{ rc.left + pad, r1.bottom + Px(2), rc.right - pad, rc.bottom - pad - BarHeight() };
		const auto line = [&](HFONT a_font, const std::wstring& a_text, RECT a_r, COLORREF a_color) {
			SelectObject(mem, a_font);
			const UINT align = a_splash ? DT_LEFT : settings.anchor.x == 1 ? DT_CENTER : settings.anchor.x == 2 ? DT_RIGHT : DT_LEFT;
			const UINT flags = DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS | align;
			if (a_shadow) {
				SetTextColor(mem, a_mask ? RGB(255, 255, 255) : RGB(0, 0, 0));
				RECT s = a_r;
				OffsetRect(&s, shadow, shadow);
				DrawTextW(mem, a_text.c_str(), static_cast<int>(a_text.size()), &s, flags);
			}
			SetTextColor(mem, a_mask ? RGB(255, 255, 255) : a_color);
			DrawTextW(mem, a_text.c_str(), static_cast<int>(a_text.size()), &a_r, flags);
		};
		const auto oldFont = SelectObject(mem, headFont);
		const auto c = settings.textColor;
		line(headFont, head, r1, c);
		if (settings.showDetail) {
			line(detailFont, detail, r2, RGB(GetRValue(c) * 85 / 100, GetGValue(c) * 85 / 100, GetBValue(c) * 85 / 100));
		}
		SelectObject(mem, oldFont);
	}

	// The box bar has a set length under the text since the box widens with long text, the splash bar spans the window.
	// It sits on the box's anchor side, so it stays put in the game window when the box widens.
	RECT BarTrack(const RECT& rc, bool a_full)
	{
		if (a_full) {
			return { rc.left, rc.bottom - BarHeight(), rc.right, rc.bottom };
		}
		const LONG space = rc.right - rc.left - 2 * Pad();
		const LONG len = settings.barLength ? std::min<LONG>(space, Px(settings.barLength)) : space;
		const LONG left = rc.left + Pad() + (settings.anchor.x == 1 ? (space - len) / 2 : settings.anchor.x == 2 ? space - len : 0);
		return { left, rc.bottom - BarHeight(), left + len, rc.bottom };
	}

	RECT BarFill(const RECT& rc, bool a_full)
	{
		RECT fill = BarTrack(rc, a_full);
		fill.right = fill.left + static_cast<LONG>((fill.right - fill.left) * Progress(a_full));
		return fill;
	}

	void DrawStatus(HDC mem, const RECT& rc, bool a_fullBar, bool a_shadow = false)
	{
		DrawLines(mem, rc, false, a_shadow, a_fullBar);
		Fill(mem, BarTrack(rc, a_fullBar), Track);
		Fill(mem, BarFill(rc, a_fullBar), settings.barColor);
	}

	// The child window (engine start): black like the game window around it.
	void Render(HDC mem, const RECT& rc)
	{
		Fill(mem, rc, RGB(0, 0, 0));
		DrawStatus(mem, rc, false);
	}

	// With an image the splash is the image inside the border, the status drawn over its bottom.
	RECT WorkArea()
	{
		MONITORINFO mi{ sizeof(mi) };
		GetMonitorInfoW(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
		return mi.rcWork;
	}

	// iSplashWidth and the height, limited to what fits on the primary monitor.
	SIZE SplashLimit()
	{
		const auto wa = WorkArea();
		return { std::min<LONG>(Px(settings.splashWidth), wa.right - wa.left), wa.bottom - wa.top };
	}

	SIZE SplashSize()
	{
		if (picture) {
			return { pictureSize.cx + 2, pictureSize.cy + 2 };
		}
		const auto limit = SplashLimit();
		const LONG cx = std::min<LONG>(limit.cx, limit.cy * 8 / 5);
		return { cx, cx * 5 / 8 };
	}

	// The pixels of any format WIC decodes (jpg, png, bmp...) as premultiplied 32-bit BGRA.
	HRESULT DecodeFile(const std::filesystem::path& a_path, std::vector<std::uint32_t>& src, UINT& w, UINT& h)
	{
		IWICImagingFactory*    factory = nullptr;
		IWICBitmapDecoder*     decoder = nullptr;
		IWICBitmapFrameDecode* frame = nullptr;
		IWICFormatConverter*   converter = nullptr;
		const auto             release = [](auto* a_p) {
			if (a_p) {
				a_p->Release();
			}
		};
		HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
		if (SUCCEEDED(hr)) {
			hr = factory->CreateDecoderFromFilename(a_path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
		}
		if (SUCCEEDED(hr)) {
			hr = decoder->GetFrame(0, &frame);
		}
		if (SUCCEEDED(hr)) {
			hr = factory->CreateFormatConverter(&converter);
		}
		if (SUCCEEDED(hr)) {
			hr = converter->Initialize(frame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
		}
		if (SUCCEEDED(hr)) {
			hr = converter->GetSize(&w, &h);
		}
		if (SUCCEEDED(hr) && (!w || !h || w > 8192 || h > 8192)) {
			hr = E_INVALIDARG;
		}
		if (SUCCEEDED(hr)) {
			src.resize(std::size_t(w) * h);
			hr = converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(src.size() * 4), reinterpret_cast<BYTE*>(src.data()));
		}
		release(converter);
		release(frame);
		release(decoder);
		release(factory);
		return hr;
	}

	// The background of the _SkyrimSELauncher.exe launcher
	bool DecodeLauncher(std::vector<std::uint32_t>& src, UINT& w, UINT& h)
	{
		wchar_t    exe[MAX_PATH];
		const auto n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
		if (!n || n == MAX_PATH) {
			return false;
		}
		const auto dir = std::filesystem::path(exe).parent_path();
		for (const auto* name : { L"SkyrimSELauncher.exe", L"_SkyrimSELauncher.exe" }) {
			const auto mod = LoadLibraryExW((dir / name).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
			if (!mod) {
				continue;
			}
			bool ok = false;
			if (const auto bmp = static_cast<HBITMAP>(LoadImageW(mod, MAKEINTRESOURCEW(103), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION))) {
				BITMAP bm{};
				if (GetObjectW(bmp, sizeof(bm), &bm) && bm.bmWidth == 835 && bm.bmHeight == 400) {
					BITMAPINFO bi{};
					bi.bmiHeader = { sizeof(BITMAPINFOHEADER), bm.bmWidth, -bm.bmHeight, 1, 32, BI_RGB };
					src.resize(std::size_t(bm.bmWidth) * bm.bmHeight);
					const auto dc = GetDC(nullptr);
					ok = GetDIBits(dc, bmp, 0, bm.bmHeight, src.data(), &bi, DIB_RGB_COLORS) == bm.bmHeight;
					ReleaseDC(nullptr, dc);
					w = bm.bmWidth;
					h = bm.bmHeight;
				}
				DeleteObject(bmp);
			}
			FreeLibrary(mod);
			if (ok) {
				return true;
			}
		}
		return false;
	}

	// Оригинал маленькой заставки; также запасной фон окна игры.
	void LoadSource()
	{
		const auto& path = settings.splashImage;
		if (!path.empty()) {
			if (const auto hr = DecodeFile(path, sourcePixels, sourceWidth, sourceHeight); FAILED(hr)) {
				logger::warn("Splash image {} not loaded ({:08X})", SKSE::stl::utf16_to_utf8(path.filename().wstring()).value_or("?"),
					static_cast<std::uint32_t>(hr));
				sourcePixels.clear();
			}
		}
		if (sourcePixels.empty()) {
			if (DecodeLauncher(sourcePixels, sourceWidth, sourceHeight)) {
				for (auto& p : sourcePixels) {
					p |= 0xFF000000;
				}
			} else {
				sourcePixels.clear();
			}
		}
		if (!sourcePixels.empty()) {
			logger::info("Startup art decoded ({}x{})", sourceWidth, sourceHeight);
		}
	}

	void LoadCoverSource(int a_width, int a_height)
	{
		const auto& path = StartupArt::IsWide(a_width, a_height) && !settings.gameSplashWideImage.empty() ?
			settings.gameSplashWideImage : settings.gameSplashImage;
		if (attemptedCoverPath == path) return;
		attemptedCoverPath = path;
		coverPixels.clear();
		if (path.empty()) return;
		const auto load = [](const std::filesystem::path& file) {
			const auto name = SKSE::stl::utf16_to_utf8(file.filename().wstring()).value_or("?");
			const auto hr = DecodeFile(file, coverPixels, coverWidth, coverHeight);
			if (SUCCEEDED(hr)) {
				logger::info("Game splash art {} decoded ({}x{})", name, coverWidth, coverHeight);
				return true;
			}
			coverPixels.clear();
			logger::warn("Game splash art {} not loaded ({:08X})", name, static_cast<std::uint32_t>(hr));
			return false;
		};
		if (!load(path) && path != settings.gameSplashImage && !settings.gameSplashImage.empty()) {
			load(settings.gameSplashImage);
		}
	}

	// Масштабируем маленькую заставку отдельно; оригинал не затемняем.
	HBITMAP LoadPicture(SIZE a_limit, SIZE& a_size)
	{
		const auto& src = sourcePixels;
		const auto w = sourceWidth, h = sourceHeight;
		if (src.empty()) {
			logger::warn("No splash image found, showing the icon");
			return nullptr;
		}

		// The source rectangle: full width unless wider than 3:1, full height unless taller than 4:3.
		const double sw = std::min<double>(w, h * 3.0), sh = std::min<double>(h, w * 0.75);
		const double sx = (w - sw) / 2, sy = (h - sh) / 2;
		const int    cx = std::min<int>(a_limit.cx, static_cast<int>(a_limit.cy * sw / sh + 0.5));
		const int    cy = std::max(StatusHeight() + Px(40), static_cast<int>(cx * sh / sw + 0.5));
		void*        bits = nullptr;
		const auto   bmp = CreateDib(cx, cy, bits);
		if (!bmp) {
			return nullptr;
		}
		auto* out = static_cast<std::uint32_t*>(bits);
		for (int y = 0; y < cy; ++y) {
			const int y0 = static_cast<int>(sy + sh * y / cy), y1 = std::max(y0 + 1, static_cast<int>(sy + sh * (y + 1) / cy));
			for (int x = 0; x < cx; ++x) {
				const int x0 = static_cast<int>(sx + sw * x / cx), x1 = std::max(x0 + 1, static_cast<int>(sx + sw * (x + 1) / cx));
				std::uint32_t sum[4]{}, n = 0;
				for (int v = y0; v < std::min<int>(y1, h); ++v) {
					for (int u = x0; u < std::min<int>(x1, w); ++u, ++n) {
						const auto p = src[std::size_t(v) * w + u];
						sum[0] += p & 0xFF;
						sum[1] += (p >> 8) & 0xFF;
						sum[2] += (p >> 16) & 0xFF;
						sum[3] += p >> 24;
					}
				}
				const auto a = n ? sum[3] / n : 0;
				out[std::size_t(y) * cx + x] = n ? (sum[0] / n) | (sum[1] / n) << 8 | (sum[2] / n) << 16 | a << 24 : 0;
				pictureAlpha |= a < 255;
			}
		}
		// Darkened towards the bottom behind the status text, so it stays readable on bright images.
		const int band = StatusHeight() + Px(40);
		for (int y = std::max(0, cy - band); y < cy; ++y) {
			const double f = double(y - (cy - band)) / band;
			const auto   keep = static_cast<std::uint32_t>(256 * (1.0 - 0.7 * f * f * (3 - 2 * f)));
			for (int x = 0; x < cx; ++x) {
				auto& p = out[std::size_t(y) * cx + x];
				p = ((p & 0xFF) * keep >> 8) | (((p >> 8) & 0xFF) * keep >> 8) << 8 | (((p >> 16) & 0xFF) * keep >> 8) << 16 | (p & 0xFF000000);
			}
		}
		a_size = { cx, cy };
		picturePixels = out;
		logger::info("Splash image ({}x{}) shown at {}x{}{}", w, h, cx, cy, pictureAlpha ? ", see-through" : "");
		return bmp;
	}

	// Minimize and close buttons in the splash's top right corner.
	enum class Button
	{
		None,
		Minimize,
		Close
	};
	Button hovered = Button::None;
	Button pressed = Button::None;  // held down, acts on release over the same button

	RECT ButtonRect(Button a_button)
	{
		RECT rc{};
		GetClientRect(splash, &rc);
		const int  w = Px(40), h = Px(28);
		const LONG right = rc.right - 1 - (a_button == Button::Minimize ? w : 0);
		return { right - w, rc.top + 1, right, rc.top + 1 + h };
	}

	Button ButtonAt(POINT a_pt)
	{
		for (const auto b : { Button::Minimize, Button::Close }) {
			const auto r = ButtonRect(b);
			if (PtInRect(&r, a_pt)) {
				return b;
			}
		}
		return Button::None;
	}

	// A translucent white layer over a_r, so the image stays visible under the hovered minimize button.
	void Lighten(HDC mem, const RECT& a_r, BYTE a_alpha)
	{
		const auto src = CreateCompatibleDC(mem);
		const auto bmp = CreateCompatibleBitmap(mem, 1, 1);
		const auto old = SelectObject(src, bmp);
		SetPixel(src, 0, 0, RGB(255, 255, 255));
		AlphaBlend(mem, a_r.left, a_r.top, a_r.right - a_r.left, a_r.bottom - a_r.top, src, 0, 0, 1, 1, { AC_SRC_OVER, 0, a_alpha, 0 });
		SelectObject(src, old);
		DeleteObject(bmp);
		DeleteDC(src);
	}

	void DrawButtons(HDC mem)
	{
		for (const auto b : { Button::Minimize, Button::Close }) {
			const auto r = ButtonRect(b);
			const bool lit = hovered == b && (pressed == Button::None || pressed == b);
			if (lit && b == Button::Close) {
				Fill(mem, r, RGB(196, 43, 28));
			} else if (lit) {
				Lighten(mem, r, 48);
			}
			const COLORREF glyph = lit ? RGB(255, 255, 255) : RGB(200, 200, 206);
			const int      cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, half = Px(5);
			const int      stroke = std::max(1, Px(1));
			if (b == Button::Minimize) {
				Fill(mem, { cx - half, cy, cx + half, cy + stroke }, glyph);
				continue;
			}
			const auto pen = CreatePen(PS_SOLID, stroke, glyph);
			const auto old = SelectObject(mem, pen);
			MoveToEx(mem, cx - half, cy - half, nullptr);
			LineTo(mem, cx + half + 1, cy + half + 1);  // LineTo leaves out the last pixel
			MoveToEx(mem, cx + half, cy - half, nullptr);
			LineTo(mem, cx - half - 1, cy + half + 1);
			SelectObject(mem, old);
			DeleteObject(pen);
		}
	}

	// The image or the logo centred in the upper part, the status at the bottom.
	void RenderSplash(HDC mem, const RECT& rc)
	{
		Fill(mem, rc, RGB(18, 18, 20));
		const auto border = CreateSolidBrush(RGB(58, 58, 64));
		FrameRect(mem, &rc, border);
		DeleteObject(border);

		const int statusHeight = StatusHeight();
		const int logoSize = Px(150);
		if (picture) {
			const auto src = CreateCompatibleDC(mem);
			const auto old = SelectObject(src, picture);
			BitBlt(mem, 1, 1, pictureSize.cx, pictureSize.cy, src, 0, 0, SRCCOPY);
			SelectObject(src, old);
			DeleteDC(src);
		} else if (logo) {
			const int top = std::max(Px(16), static_cast<int>(rc.bottom - statusHeight - logoSize) / 2);
			DrawIconEx(mem, (rc.right - logoSize) / 2, top, logo, logoSize, logoSize, 0, nullptr, DI_NORMAL);
		}
		DrawStatus(mem, { rc.left + 1, rc.bottom - statusHeight - 1, rc.right - 1, rc.bottom - 1 }, true, picture != nullptr && settings.textShadow);
		DrawButtons(mem);
	}

	// A soft dark glow around the text coverage: two box blurs each way, then boosted so it is dense next to the strokes.
	std::vector<std::uint8_t> Halo(const std::vector<std::uint8_t>& a_cover, LONG a_w, LONG a_h)
	{
		const int                  r = std::max(1, Px(3));
		std::vector<std::uint32_t> a(a_cover.begin(), a_cover.end());
		std::vector<std::uint32_t> b(a.size());
		const auto blur = [&](std::vector<std::uint32_t>& a_src, std::vector<std::uint32_t>& a_dst, LONG a_len, LONG a_lines, std::size_t a_step, std::size_t a_stride) {
			for (LONG l = 0; l < a_lines; ++l) {
				const std::size_t base = l * a_stride;
				for (LONG i = 0; i < a_len; ++i) {
					std::uint32_t sum = 0;
					for (LONG k = std::max(0L, i - r); k <= std::min(a_len - 1, i + static_cast<LONG>(r)); ++k) {
						sum += a_src[base + k * a_step];
					}
					a_dst[base + i * a_step] = sum / (2 * r + 1);
				}
			}
		};
		for (int pass = 0; pass < 2; ++pass) {
			blur(a, b, a_w, a_h, 1, a_w);
			blur(b, a, a_h, a_w, a_w, 1);
		}
		std::vector<std::uint8_t> out(a.size());
		for (std::size_t i = 0; i < a.size(); ++i) {
			out[i] = static_cast<std::uint8_t>(std::min<std::uint32_t>(a[i] * 4, 255) * 200 / 255);
		}
		return out;
	}

	// Premultiplied text lines: a color pass on black plus an all-white pass whose grayscale coverage is the alpha.
	std::vector<std::uint32_t> TextPixels(SIZE a_size, bool a_splash)
	{
		void*      bits = nullptr;
		const auto bmp = CreateDib(a_size.cx, a_size.cy, bits);
		if (!bmp) {
			return {};
		}
		const auto  mem = CreateCompatibleDC(nullptr);
		const auto  oldBmp = SelectObject(mem, bmp);
		const RECT  rc{ 0, 0, a_size.cx, a_size.cy };
		const auto* px = static_cast<const std::uint32_t*>(bits);
		const auto  n = static_cast<std::size_t>(a_size.cx) * a_size.cy;

		Fill(mem, rc, RGB(0, 0, 0));
		DrawLines(mem, rc, false, false, a_splash);
		GdiFlush();
		std::vector<std::uint32_t> out(px, px + n);
		Fill(mem, rc, RGB(0, 0, 0));
		DrawLines(mem, rc, true, false, a_splash);
		GdiFlush();
		std::vector<std::uint8_t> cover(n);
		for (std::size_t i = 0; i < n; ++i) {
			cover[i] = static_cast<std::uint8_t>((px[i] >> 8) & 0xFF);
		}
		const auto halo = settings.textShadow ? Halo(cover, a_size.cx, a_size.cy) : std::vector<std::uint8_t>(n);
		for (std::size_t i = 0; i < n; ++i) {
			const std::uint32_t a = cover[i];
			const auto          c = out[i];
			const auto          ch = [&](int a_shift) { return std::min<std::uint32_t>((c >> a_shift) & 0xFF, a) << a_shift; };
			// The text over its black halo, so it reads on bright frames like the Bethesda logo.
			const std::uint32_t alpha = a + halo[i] * (255 - a) / 255;
			out[i] = ch(0) | ch(8) | ch(16) | (alpha << 24);
		}
		SelectObject(mem, oldBmp);
		DeleteDC(mem);
		DeleteObject(bmp);
		return out;
	}

	// A see-through image: the window takes premultiplied pixels, GDI writes no alpha so it is set here for what GDI draws.
	void PresentLayered()
	{
		RECT rc{};
		GetClientRect(splash, &rc);
		void*      bits = nullptr;
		const auto bmp = CreateDib(rc.right, rc.bottom, bits);
		if (!bmp) {
			return;
		}
		const auto mem = CreateCompatibleDC(nullptr);
		const auto oldBmp = SelectObject(mem, bmp);
		auto*      px = static_cast<std::uint32_t*>(bits);
		const auto at = [&](LONG a_x, LONG a_y) -> std::uint32_t& { return px[std::size_t(a_y) * rc.right + a_x]; };
		const auto mix = [](std::uint32_t a_top, std::uint32_t a_under) {
			const std::uint32_t keep = 255 - (a_top >> 24);
			std::uint32_t       out = 0;
			for (const int shift : { 0, 8, 16, 24 }) {
				out |= (((a_top >> shift) & 0xFF) + ((a_under >> shift) & 0xFF) * keep / 255) << shift;
			}
			return out;
		};
		const auto opaque = [&](const RECT& a_r) {
			for (LONG y = a_r.top; y < a_r.bottom; ++y) {
				for (LONG x = a_r.left; x < a_r.right; ++x) {
					at(x, y) |= 0xFF000000;
				}
			}
		};

		for (LONG y = 0; y < pictureSize.cy; ++y) {
			std::copy_n(picturePixels + std::size_t(y) * pictureSize.cx, pictureSize.cx, &at(1, y + 1));
		}
		const RECT box{ 1, rc.bottom - StatusHeight() - 1, rc.right - 1, rc.bottom - 1 };
		const SIZE boxSize{ box.right - box.left, box.bottom - box.top };
		if (const auto text = TextPixels(boxSize, true); !text.empty()) {
			for (LONG y = 0; y < boxSize.cy; ++y) {
				for (LONG x = 0; x < boxSize.cx; ++x) {
					auto& p = at(box.left + x, box.top + y);
					p = mix(text[std::size_t(y) * boxSize.cx + x], p);
				}
			}
		}
		// The buttons get an opaque backing, they could not be seen or clicked over a transparent part of the image.
		const auto minimize = ButtonRect(Button::Minimize);
		const auto close = ButtonRect(Button::Close);
		const RECT buttons{ minimize.left, minimize.top, close.right, close.bottom };
		for (LONG y = buttons.top; y < buttons.bottom; ++y) {
			for (LONG x = buttons.left; x < buttons.right; ++x) {
				auto& p = at(x, y);
				p = mix(p, 0xFF121214);
			}
		}
		const auto track = BarTrack(box, true);
		Fill(mem, track, Track);
		Fill(mem, BarFill(box, true), settings.barColor);
		DrawButtons(mem);
		GdiFlush();
		opaque(track);
		opaque(buttons);

		SIZE          size{ rc.right, rc.bottom };
		POINT         from{};
		BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
		if (!UpdateLayeredWindow(splash, nullptr, nullptr, &size, mem, &from, 0, &blend, ULW_ALPHA)) {
			static bool logged = false;
			if (!std::exchange(logged, true)) {
				logger::error("UpdateLayeredWindow failed ({})", GetLastError());
			}
		}
		SelectObject(mem, oldBmp);
		DeleteDC(mem);
		DeleteObject(bmp);
	}
	// Окно принадлежит игре, но рисуется своим потоком. Фон пересчитывается только при изменении размера.
	bool ResizeCover(const RECT& a_rect)
	{
		const int cx = a_rect.right - a_rect.left, cy = a_rect.bottom - a_rect.top;
		if (cx <= 0 || cy <= 0) {
			return false;
		}
		if (coverBitmap && cx == coverRect.right - coverRect.left && cy == coverRect.bottom - coverRect.top) {
			return true;
		}
		LoadCoverSource(cx, cy);
		const auto& pixels = coverPixels.empty() ? sourcePixels : coverPixels;
		const int w = coverPixels.empty() ? sourceWidth : coverWidth;
		const int h = coverPixels.empty() ? sourceHeight : coverHeight;
		if (pixels.empty()) return false;
		const auto dc = GetDC(nullptr);
		const auto mem = CreateCompatibleDC(dc);
		const auto bmp = CreateCompatibleBitmap(dc, cx, cy);
		ReleaseDC(nullptr, dc);
		if (!mem || !bmp) {
			if (mem) DeleteDC(mem);
			if (bmp) DeleteObject(bmp);
			return false;
		}
		const auto old = SelectObject(mem, bmp);
		const auto crop = StartupArt::Cover(w, h, cx, cy);
		BITMAPINFO bi{};
		bi.bmiHeader = { sizeof(bi.bmiHeader), w, -h, 1, 32, BI_RGB };
		SetStretchBltMode(mem, HALFTONE);
		SetBrushOrgEx(mem, 0, 0, nullptr);
		const auto result = StretchDIBits(mem, 0, 0, cx, cy, crop.x, crop.y,
			crop.width, crop.height, pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
		SelectObject(mem, old);
		DeleteDC(mem);
		if (!result || result == GDI_ERROR) {
			DeleteObject(bmp);
			return false;
		}
		if (coverBitmap) DeleteObject(coverBitmap);
		coverBitmap = bmp;
		return true;
	}

	void PaintCover()
	{
		PAINTSTRUCT ps{};
		const auto dc = BeginPaint(gameCover, &ps);
		if (coverBitmap) {
			const auto mem = CreateCompatibleDC(dc);
			const auto old = SelectObject(mem, coverBitmap);
			const auto& r = ps.rcPaint;
			BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, mem, r.left, r.top, SRCCOPY);
			SelectObject(mem, old);
			DeleteDC(mem);
			shaderCapture.Draw(dc);
			coverPanel.Draw(dc, coverLayout, settings, head, detail, Progress(false));
		}
		EndPaint(gameCover, &ps);
	}

	void StopShaderCapture()
	{
		const auto bounds = shaderCapture.Bounds();
		shaderCapture.Stop();
		shaderView = ShaderView::Inactive;
		if (shaderAperture) DeleteObject(shaderAperture);
		shaderAperture = nullptr;
		if (gameCover && !IsRectEmpty(&bounds)) InvalidateRect(gameCover, &bounds, FALSE);
	}

	void DestroyCover()
	{
		StopShaderCapture();
		if (gameCover) {
			DestroyWindow(gameCover);
			gameCover = nullptr;
			logger::info("[{:6.1f} s] Game splash removed", Status::Uptime());
		}
		if (coverBitmap) {
			DeleteObject(coverBitmap);
			coverBitmap = nullptr;
		}
		coverRect = {};
		coverLayout = {};
		coverPanel.Reset();
		nativeShaderArea = false;
	}

	// Запасной путь для систем без Windows Graphics Capture: показываем нативную область напрямую.
	bool UpdateShaderArea(SIZE size, bool show)
	{
		HRGN region = nullptr;
		if (show) {
			const auto area = Startup::NativeShaderArea(size.cx, size.cy);
			region = CreateRectRgn(0, 0, size.cx, size.cy);
			const auto hole = shaderAperture ? shaderAperture : CreateRectRgn(0, 0, area.width, area.height);
			const bool ok = region && hole && CombineRgn(region, region, hole, RGN_DIFF) != ERROR;
			if (hole && !shaderAperture) DeleteObject(hole);
			if (!ok) {
				if (region) DeleteObject(region);
				return false;
			}
		}
		if (!SetWindowRgn(gameCover, region, TRUE)) {
			if (region) DeleteObject(region);
			return false;
		}
		if (show != nativeShaderArea) {
			logger::info("[{:6.1f} s] Native CS status area {}", Status::Uptime(), show ? "visible" : "closed");
		}
		nativeShaderArea = show;
		return true;
	}

	bool UpdateShaderArt(SIZE size, Startup::NativeStage stage)
	{
		const double now = Status::Uptime();
		if (shaderView != ShaderView::Inactive &&
			(size.cx != shaderClientSize.cx || size.cy != shaderClientSize.cy)) {
			StopShaderCapture();
		}
		if (stage != shaderViewStage) {
			if (shaderView == ShaderView::Capture && stage != Startup::NativeStage::Inactive) {
				// Новая стадия может менять размеры окна. Продолжаем захват без пересоздания D3D.
				shaderCapture.ForgetCardRegion();
				shaderCardWatch = { now };
			} else {
				StopShaderCapture();
			}
			shaderViewStage = stage;
		}
		if (stage == Startup::NativeStage::Inactive) return false;
		const bool allowUnmeasured = stage != Startup::NativeStage::Compiling;
		if (shaderView == ShaderView::Inactive) {
			shaderClientSize = size;
			shaderCardWatch = { now };
			shaderPollAt = now;
			shaderView = shaderCapture.Start(game) ? ShaderView::Capture :
				allowUnmeasured ? ShaderView::Aperture : ShaderView::Deferred;
			logger::info("[{:6.1f} s] Native CS status: {}", now,
				shaderView == ShaderView::Capture ? "capturing game window" :
				shaderView == ShaderView::Aperture ? "capture unavailable, using native area" :
				"capture unavailable before blocking wait, deferring unmeasured area");
			if (shaderView == ShaderView::Aperture) {
				shaderApertureDirty = true;
			}
		}
		if (shaderView == ShaderView::Capture && now >= shaderPollAt) {
			shaderPollAt = now + 0.2;  // Текст и прогресс CS обновляются медленно; не копируем каждый кадр.
			const auto previous = shaderCapture.Bounds();
			const auto result = shaderCapture.Poll(size);
			if (result == Startup::ShaderCapture::Result::Updated) {
				const auto bounds = shaderCapture.Bounds();
				if (!EqualRect(&previous, &bounds)) InvalidateRect(gameCover, &previous, FALSE);
				InvalidateRect(gameCover, &bounds, FALSE);
			}
			const bool freshCard = result != Startup::ShaderCapture::Result::NoFrame &&
				result != Startup::ShaderCapture::Result::Failed && shaderCapture.Visible();
			if (shaderCardWatch.Observe(now, freshCard)) {
				logger::info("[{:6.1f} s] Native CS card composited over startup art", now);
			}
			const bool failed = result == Startup::ShaderCapture::Result::Failed;
			const bool reveal = shaderCardWatch.ShouldReveal(now, failed, allowUnmeasured);
			if (failed || reveal) {
				// Сохраняем последнюю успешную маску до уничтожения захвата.
				const auto measured = reveal ? shaderCapture.CopyLastCardRegion() : nullptr;
				if (!measured && !allowUnmeasured) {
					StopShaderCapture();
					shaderView = ShaderView::Deferred;
					logger::info("[{:6.1f} s] Native CS capture unavailable before blocking wait, deferring unmeasured area", now);
					return false;
				}
				logger::warn("[{:6.1f} s] Native CS capture {} ({}), revealing native area",
					now, shaderCardWatch.seen ? "lost the card" : "never acquired the card",
					failed ? "capture failed" :
					result == Startup::ShaderCapture::Result::NoFrame ? "no fresh frame" : "card not recognized");
				StopShaderCapture();
				shaderAperture = measured;
				shaderApertureDirty = true;
				RECT bounds{};
				if (measured && GetRgnBox(measured, &bounds) != ERROR) {
					logger::info("Native CS aperture: measured contour ({},{})-({},{})",
						bounds.left, bounds.top, bounds.right, bounds.bottom);
				} else {
					logger::warn("Native CS aperture: no measured contour, using full status area");
				}
				shaderView = ShaderView::Aperture;
			}
		}
		return shaderView == ShaderView::Aperture;
	}

	bool UpdateCover(bool a_changed)
	{
		if (!IsWindow(gameCover)) return false;
		if (IsIconic(game) || !IsWindowVisible(game)) {
			if (shaderView != ShaderView::Inactive) StopShaderCapture();
			ShowWindow(gameCover, SW_HIDE);
			return true;
		}
		RECT rc{};
		if (!GetClientRect(game, &rc) || rc.right <= 0 || rc.bottom <= 0) {
			return true;
		}
		POINT origin{};
		if (!ClientToScreen(game, &origin)) return true;
		OffsetRect(&rc, origin.x, origin.y);
		const bool moved = !EqualRect(&rc, &coverRect);
		if (!ResizeCover(rc)) return false;
		const auto nextLayout = CoverPanel::Layout({ rc.right - rc.left, rc.bottom - rc.top }, settings);
		const bool layout = !EqualRect(&nextLayout.bounds, &coverLayout.bounds);
		const auto previous = coverLayout.bounds;
		coverLayout = nextLayout;
		const bool reveal = UpdateShaderArt({ rc.right - rc.left, rc.bottom - rc.top },
			shaderStartup.CoverStage(Status::dataLoaded, Status::mainMenu));
		const bool regionChanged = reveal != nativeShaderArea || (reveal && (shaderApertureDirty ||
			rc.right - rc.left != coverRect.right - coverRect.left || rc.bottom - rc.top != coverRect.bottom - coverRect.top));
		if (regionChanged && !UpdateShaderArea({ rc.right - rc.left, rc.bottom - rc.top }, reveal)) {
			logger::warn("Could not update native Community Shaders area; removing startup cover");
			return false;
		}
		shaderApertureDirty = false;
		if (moved || !IsWindowVisible(gameCover)) {
			coverRect = rc;
			if (!SetWindowPos(gameCover, nullptr, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
					SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_SHOWWINDOW)) {
				return false;
			}
			InvalidateRect(gameCover, nullptr, FALSE);
			UpdateWindow(gameCover);
			if (!coverLogged) {
				coverLogged = true;
				logger::info("[{:6.1f} s] Game splash shown ({}x{})", Status::Uptime(), rc.right - rc.left, rc.bottom - rc.top);
			}
		} else if (a_changed || layout) {
			if (layout) InvalidateRect(gameCover, &previous, FALSE);
			InvalidateRect(gameCover, &coverLayout.bounds, FALSE);
		}
		return true;
	}

	bool CreateCover()
	{
		if (!settings.gameSplash || GetModuleHandleW(L"winewayland.drv")) return false;
		// Не topmost: Alt+Tab и чужие приложения остаются штатными. Layered + transparent пропускает мышь.
		gameCover = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
			ClassName, L"SkyLine", WS_POPUP, 0, 0, 0, 0, game, nullptr, GetModuleHandleW(nullptr), nullptr);
		if (!gameCover || !SetLayeredWindowAttributes(gameCover, 0, 255, LWA_ALPHA) || !UpdateCover(true)) {
			logger::warn("Game splash unavailable, using normal startup status");
			DestroyCover();
			return false;
		}
		return true;
	}

	void Paint(HWND a_hwnd)
	{
		PAINTSTRUCT ps;
		const auto  dc = BeginPaint(a_hwnd, &ps);
		if (a_hwnd == splash && pictureAlpha) {
			PresentLayered();
			EndPaint(a_hwnd, &ps);
			return;
		}
		RECT        rc;
		GetClientRect(a_hwnd, &rc);
		const auto mem = CreateCompatibleDC(dc);
		const auto bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
		const auto oldBmp = SelectObject(mem, bmp);
		if (a_hwnd == splash) {
			RenderSplash(mem, rc);
		} else {
			Render(mem, rc);
		}
		BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
		SelectObject(mem, oldBmp);
		DeleteObject(bmp);
		DeleteDC(mem);
		EndPaint(a_hwnd, &ps);
	}

	POINT dragOffset{};  // cursor position inside the splash while it is dragged
	void  CloseGame();

	void SetHovered(Button a_button)
	{
		if (hovered != a_button) {
			hovered = a_button;
			InvalidateRect(splash, nullptr, FALSE);
		}
	}

	constexpr UINT    CloseSplashMsg = WM_APP + 1;
	std::atomic<HWND> hookedSplash = nullptr;  // under Wine's Wayland driver, closed just before the game creates its window
	void              DestroySplash();

	LRESULT CALLBACK WndProc(HWND a_hwnd, UINT a_msg, WPARAM a_wp, LPARAM a_lp)
	{
		const POINT pt{ GET_X_LPARAM(a_lp), GET_Y_LPARAM(a_lp) };
		switch (a_msg) {
		case CloseSplashMsg:
			DestroySplash();
			return 0;
		case WM_NCACTIVATE:
			if (a_hwnd == splash && a_wp) {
				splashFocused = true;
			}
			break;
		case WM_PAINT:
			if (a_hwnd == gameCover) {
				PaintCover();
				return 0;
			}
			if (a_hwnd == window || a_hwnd == splash) {
				Paint(a_hwnd);
				return 0;
			}
			break;
		case WM_NCHITTEST:
			if (a_hwnd != splash) {
				return HTTRANSPARENT;
			}
			break;
		// Splash: dragged anywhere by hand, HTCAPTION hands the move to the WM and stutters on the first drag under Wine.
		case WM_LBUTTONDOWN:
			if (a_hwnd == splash) {
				if (const auto b = ButtonAt(pt); b != Button::None) {
					pressed = b;
					SetCapture(splash);
					InvalidateRect(splash, nullptr, FALSE);
					return 0;
				}
				POINT cursor{};
				RECT  r{};
				GetCursorPos(&cursor);
				GetWindowRect(splash, &r);
				dragOffset = { cursor.x - r.left, cursor.y - r.top };
				SetCapture(splash);
				return 0;
			}
			break;
		case WM_MOUSEMOVE:
			if (a_hwnd == splash && GetCapture() == splash && pressed == Button::None) {
				POINT cursor{};
				GetCursorPos(&cursor);
				SetWindowPos(splash, nullptr, cursor.x - dragOffset.x, cursor.y - dragOffset.y, 0, 0,
					SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
				return 0;
			}
			if (a_hwnd == splash) {
				TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, splash, 0 };
				TrackMouseEvent(&tme);
				SetHovered(ButtonAt(pt));
				return 0;
			}
			break;
		case WM_MOUSELEAVE:
			if (a_hwnd == splash) {
				SetHovered(Button::None);
				return 0;
			}
			break;
		case WM_LBUTTONUP:
			if (a_hwnd == splash && GetCapture() == splash) {
				const auto was = pressed;
				ReleaseCapture();
				if (was != Button::None && ButtonAt(pt) == was) {
					SetHovered(Button::None);
					if (was == Button::Close) {
						CloseGame();
					} else {
						ShowWindow(splash, SW_MINIMIZE);
					}
				}
				return 0;
			}
			break;
		case WM_CAPTURECHANGED:
			if (a_hwnd == splash && pressed != Button::None) {
				pressed = Button::None;
				InvalidateRect(splash, nullptr, FALSE);
			}
			break;
		case WM_CLOSE:
			if (a_hwnd == splash) {
				CloseGame();  // Alt+F4 or the taskbar close quits the game like the close button
				return 0;
			}
			break;
		case WM_MOUSEACTIVATE:
			if (a_hwnd != splash) {
				return MA_NOACTIVATE;
			}
			break;
		case WM_ERASEBKGND:
			return 1;
		}
		return DefWindowProcW(a_hwnd, a_msg, a_wp, a_lp);
	}

	void CreateOverlay(HWND a_parent)
	{
		window = CreateWindowExW(WS_EX_NOPARENTNOTIFY | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE, ClassName,
			L"SkyLine", WS_CHILD | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, Px(300), Px(48), a_parent, nullptr,
			GetModuleHandleW(nullptr), nullptr);
		if (!window) {
			logger::error("CreateWindowEx failed ({})", GetLastError());
			return;
		}
		// DPI awareness of the game window and ours (0 unaware, 1 system, 2 per monitor), the child must stay 2 to be sized right.
		using Context_t = HANDLE(WINAPI*)(HWND);
		using Awareness_t = int(WINAPI*)(HANDLE);
		const auto user32 = GetModuleHandleW(L"user32.dll");
		const auto context = reinterpret_cast<Context_t>(GetProcAddress(user32, "GetWindowDpiAwarenessContext"));
		const auto awareness = reinterpret_cast<Awareness_t>(GetProcAddress(user32, "GetAwarenessFromDpiAwarenessContext"));
		if (context && awareness) {
			logger::info("[{:6.1f} s] DPI awareness: game window {}, status window {}", Status::Uptime(),
				awareness(context(a_parent)), awareness(context(window)));
		}
		Layout();
		ShowWindow(window, SW_SHOWNA);
	}

	POINT splashAt{};

	// Not topmost, draggable anywhere, and reopened where it was left if that is still on a monitor.
	void CreateSplash()
	{
		const auto size = SplashSize();
		const auto wa = WorkArea();
		splashAt = { wa.left + (wa.right - wa.left - size.cx) / 2, wa.top + (wa.bottom - wa.top - size.cy) / 2 };
		if (const auto& p = Status::splashPos) {
			const RECT r{ p->x, p->y, p->x + size.cx, p->y + size.cy };
			if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) {
				splashAt = *p;
			}
		}
		// A normal app window, so it is in the taskbar and alt-tab (Wine leaves NOACTIVATE windows out of both).
		// WS_MINIMIZEBOX tells the window manager (via Wine's Motif hints) that it may be minimized.
		splash = CreateWindowExW(WS_EX_APPWINDOW | (pictureAlpha ? WS_EX_LAYERED : 0), ClassName, L"Запуск Skyrim", WS_POPUP | WS_MINIMIZEBOX, splashAt.x,
			splashAt.y, size.cx, size.cy, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
		if (!splash) {
			logger::error("CreateWindowEx (splash) failed ({})", GetLastError());
			return;
		}
		for (const auto [type, metric] : { std::pair{ ICON_SMALL, SM_CXSMICON }, std::pair{ ICON_BIG, SM_CXICON } }) {
			const auto px = GetSystemMetrics(metric);
			if (const auto icon = LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), IMAGE_ICON, px, px, LR_SHARED)) {
				SendMessageW(splash, WM_SETICON, type, reinterpret_cast<LPARAM>(icon));
			}
		}
		if (pictureAlpha) {
			PresentLayered();  // a layered window shows nothing until it has pixels
		}
		// Activated like any starting program, KWin keeps a new window that is not activated behind the active one.
		ShowWindow(splash, SW_SHOW);
	}

	void DestroySplash()
	{
		hookedSplash = nullptr;
		if (splash) {
			RECT r{};
			GetWindowRect(splash, &r);
			if (r.left != splashAt.x || r.top != splashAt.y) {
				Status::splashPos = POINT{ r.left, r.top };
				Status::SaveState(Status::last);  // the last start stays as loaded until this one finishes
			}
			DestroyWindow(splash);
			splash = nullptr;
		}
	}

	// Closing the splash ends the whole game. The game's threads are busy loading and can't be asked to quit.
	void CloseGame()
	{
		logger::info("[{:6.1f} s] Splash closed, closing the game", Status::Uptime());
		DestroySplash();
		spdlog::default_logger()->flush();
		TerminateProcess(GetCurrentProcess(), 0);
	}

	// Premultiplied pixels for the Present hook.
	void PublishFrame()
	{
		const auto size = BoxSize();
		auto       out = TextPixels(size, false);
		if (out.empty()) {
			return;
		}
		const RECT rc{ 0, 0, size.cx, size.cy };
		// Opaque, so the track stays visible over dark loading screens.
		const auto opaque = [](COLORREF a_c) { return 0xFF000000u | (GetRValue(a_c) << 16) | (GetGValue(a_c) << 8) | GetBValue(a_c); };
		const auto put = [&](const RECT& a_r, std::uint32_t a_pixel) {
			for (LONG y = std::max(a_r.top, 0L); y < std::min(a_r.bottom, static_cast<LONG>(size.cy)); ++y) {
				for (LONG x = std::max(a_r.left, 0L); x < std::min(a_r.right, static_cast<LONG>(size.cx)); ++x) {
					out[static_cast<std::size_t>(y) * size.cx + x] = a_pixel;
				}
			}
		};
		put(BarTrack(rc, false), opaque(Track));
		put(BarFill(rc, false), opaque(settings.barColor));
		Frame::Publish(std::move(out), size.cx, size.cy, Where());
	}

	// What made a window that can't be the game window, e.g. another plugin's splash, "" when it can be.
	std::string ForeignWindow(HWND a_hwnd)
	{
		const auto instance = reinterpret_cast<HMODULE>(GetClassLongPtrW(a_hwnd, GCLP_HMODULE));
		wchar_t    wpath[1024];
		if (instance && GetModuleFileNameW(instance, wpath, static_cast<DWORD>(std::size(wpath)))) {
			const auto path = SKSE::stl::utf16_to_utf8(wpath).value_or(""s);
			if (Lower(path).find("\\skse\\plugins\\") != std::string::npos) {
				return std::string(BaseName(path));
			}
		}
		// The game window is an unowned window, neither layered nor a tool window.
		const auto exStyle = GetWindowLongPtrW(a_hwnd, GWL_EXSTYLE);
		if (GetWindow(a_hwnd, GW_OWNER) || (exStyle & (WS_EX_LAYERED | WS_EX_TOOLWINDOW))) {
			char name[256]{};
			GetClassNameA(a_hwnd, name, static_cast<int>(std::size(name)));
			return "window class "s + name;
		}
		return {};
	}

	// a_foreign gets what made the first window of this process left out as not the game's.
	HWND FindGameWindow(std::string* a_foreign = nullptr)
	{
		struct Search
		{
			DWORD        pid;
			HWND         best;
			long         area;
			std::string* foreign;
		} s{ GetCurrentProcessId(), nullptr, 0, a_foreign };
		EnumWindows(
			[](HWND a_hwnd, LPARAM a_lp) -> BOOL {
				auto& s = *reinterpret_cast<Search*>(a_lp);
				DWORD pid = 0;
				GetWindowThreadProcessId(a_hwnd, &pid);
				if (pid != s.pid || a_hwnd == window || a_hwnd == splash || a_hwnd == gameCover || !IsWindowVisible(a_hwnd)) {
					return TRUE;
				}
				if (Startup::IsDialog(a_hwnd)) {
					Status::startupDialog = true;
					return TRUE;
				}
				RECT r{};
				GetClientRect(a_hwnd, &r);
				const long area = (r.right - r.left) * (r.bottom - r.top);
				if (r.right - r.left < 320 || r.bottom - r.top < 240) {
					return TRUE;
				}
				if (auto by = ForeignWindow(a_hwnd); !by.empty()) {
					if (s.foreign && s.foreign->empty()) {
						*s.foreign = std::move(by);
					}
					return TRUE;
				}
				if (area > s.area) {
					s.best = a_hwnd;
					s.area = area;
				}
				return TRUE;
			},
			reinterpret_cast<LPARAM>(&s));
		return s.best;
	}

	// Loading screens after startup: the bar and status are drawn into its frames from the load's start
	bool             loadVisible = false;
	std::uint32_t    loadTracked = 0;  // the load the values below are for
	std::uint32_t    loadLogged = 0;   // the last load whose end was logged
	double           loadTraceAt = 0;
	std::uint64_t    loadCounts = 0;  // done plus total, to tell when the counts last moved
	double           loadMovedAt = 0;
	double           loadValueAt = 0;  // when the bar last moved
	std::deque<std::pair<double, std::uint64_t>> loadTotals;  // the last second's queue totals

	std::string QueueCounts(const LoadScreen::Snapshot& a_s)
	{
		std::string s;
		for (std::size_t q = 0; q < LoadScreen::kQueues; ++q) {
			if (a_s.counted[q] && a_s.total[q]) {
				s += std::format("{}{} {}/{}", s.empty() ? "" : ", ", LoadScreen::queueNames[q], a_s.done[q], a_s.total[q]);
			}
		}
		return s.empty() ? "no queued work"s : s;
	}

	void ComposeLoad(const LoadScreen::Snapshot& a_s, double a_now)
	{
		std::string file;
		double      fileAt = 0;
		{
			std::scoped_lock l{ Status::shared.lock };
			file = Status::shared.file;
			fileAt = Status::shared.fileAt;
		}
		std::string h;
		if (a_s.saveSize && a_s.saveRead < a_s.saveSize) {
			h = std::format("Чтение сохранения {:.1f}/{:.1f} МБ", a_s.saveRead / 1048576.0, a_s.saveSize / 1048576.0);
		} else {
			h = a_s.cell.empty() ? "Загрузка"s : "Загрузка: " + a_s.cell;
		}
		std::string d = std::format("{:.0f} с", a_now - a_s.startedAt);
		if (!file.empty() && a_now - fileAt < 1.5) {
			d += " · " + file;
		}
		if (mainBusy.IsPlugin()) {
			d += " · работает " + mainBusy.shown;
		}
		head = Wide(h);
		detail = Wide(d);
	}

	void LoadTick()
	{
		static int ticks = 0;
		const auto s = LoadScreen::Take();
		const auto t = Status::Uptime();
		if (s.id != loadTracked) {
			loadTracked = s.id;
			loadValue = 0;
			loadValueAt = s.startedAt;
			loadCounts = 0;
			loadMovedAt = s.startedAt;
			loadTraceAt = 0;
			loadTotals.clear();
			width = 0;
		}
		if (const auto counts = s.Done() + s.Total(); counts != loadCounts) {
			loadCounts = counts;
			loadMovedAt = s.active ? t : s.endedAt;
		}
		const auto   total = s.Total();
		const double raw = s.Progress();
		if (!s.active) {
			if (s.id && loadLogged != s.id) {
				loadLogged = s.id;
				logger::info("[{:6.1f} s] Load {} summary: {:.1f} s, {}, counts last moved at +{:.1f} s, bar last moved at +{:.1f} s to {:.0f}%, save read {}/{} bytes",
					s.endedAt, s.id, s.endedAt - s.startedAt, QueueCounts(s), loadMovedAt - s.startedAt, loadValueAt - s.startedAt,
					loadValue * 100, s.saveRead, s.saveSize);
			}
			if (loadVisible) {
				loadVisible = false;
				Frame::ShowDuringLoad(false);
			}
			return;
		}
		const double elapsed = t - s.startedAt;
		// The bar moves only once the total grew less than 10% over the last second, early ratios over a few items said nothing.
		loadTotals.emplace_back(t, total);
		while (loadTotals.size() > 1 && t - loadTotals[1].first >= 1.0) {
			loadTotals.pop_front();
		}
		const bool settled = t - loadTotals.front().first >= 1.0 && total * 10 < loadTotals.front().second * 11;
		if (settled && std::min(raw, 0.99) > loadValue) {
			loadValue = std::min(raw, 0.99);  // the last bit is the loading screen closing
			loadValueAt = t;
		}
		if (t - loadTraceAt >= 1.0) {
			loadTraceAt = t;
			const auto last = Frame::LastPresent();
			logger::info("[{:6.1f} s] Load {} +{:.1f} s: {:.0f}% done, bar {:.0f}%, {}, save read {}/{}, last frame {:.1f} s ago, counts moved {:.1f} s ago{}{}",
				t, s.id, elapsed, raw * 100, loadValue * 100, QueueCounts(s), s.saveRead, s.saveSize, last > 0 ? t - last : -1.0,
				t - loadMovedAt, s.item.empty() ? ""s : ", last item " + s.item + " (" + s.plugin + ")", s.cell.empty() ? ""s : " in " + s.cell);
		}
		if (!game || !IsWindow(game)) {
			game = FindGameWindow();
			if (!game) {
				return;
			}
		}
		if (!hooked) {
			hooked = Frame::TryHook();
		}
		if (++ticks % 10 == 1) {
			Sampler::RefreshModules();
		}
		if (mainSampler.Id()) {
			mainBusy.Add(mainSampler.Sample());
		}
		ComposeLoad(s, t);
		PublishFrame();
		if (!loadVisible) {
			loadVisible = true;
			Frame::ShowDuringLoad(true);
			logger::info("[{:6.1f} s] Load {} status shown", t, s.id);
		}
	}

	void AttachGameWindow()
	{
		if (game || closing || Status::startupDialog) return;
		static bool foreignLogged = false;
		std::string foreign;
		const auto g = FindGameWindow(splash || !foreignLogged ? &foreign : nullptr);
		if (!foreign.empty() && !foreignLogged) {
			foreignLogged = true;
			logger::info("[{:6.1f} s] Not the game window: {}", Status::Uptime(), foreign);
		}
		if (splash && !g && !foreign.empty()) {
			DestroySplash();
			logger::info("[{:6.1f} s] Another splash is up ({}), splash closed", Status::Uptime(), foreign);
		}
		if (!g || Status::startupDialog) return;
		game = g;
		GetWindowRect(game, &gameRect);
		logger::info("[{:6.1f} s] Game window found ({}x{})", Status::Uptime(), gameRect.right - gameRect.left,
			gameRect.bottom - gameRect.top);
		if (!windowAt) {
			splashFrom = Progress(true);
			windowAt = Status::Uptime();
			splashEstimate.Close(windowAt);
			gameEstimate.entered[0] = windowAt;
			scanFiles = Status::looseFiles;
		}
		// Дренируем уже доставленную деактивацию заставки до связывания очередей окон.
		if (splash && splashFocused && GetActiveWindow() == splash && GetForegroundWindow() != splash) {
			const double until = Status::Uptime() + 0.5;
			MSG m;
			bool quit = false;
			while (splash && GetActiveWindow() == splash && Status::Uptime() < until && !quit) {
				while (PeekMessageW(&m, nullptr, 0, WM_TIMER - 1, PM_REMOVE) || PeekMessageW(&m, nullptr, WM_TIMER + 1, 0xFFFFFFFF, PM_REMOVE)) {
					if (m.message == WM_QUIT) {
						PostQuitMessage(static_cast<int>(m.wParam));
						quit = true;
						break;
					}
					DispatchMessageW(&m);
				}
				MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
			}
			logger::info("[{:6.1f} s] Splash deactivation was still queued, {}", Status::Uptime(),
				splash && GetActiveWindow() == splash ? "still active after 0.5 s" : "handled");
		}
		if (splash && !splashFocused && GetActiveWindow() == splash && GetForegroundWindow() != splash) {
			DestroySplash();
			logger::info("[{:6.1f} s] Splash closed early, it was active but never in front", Status::Uptime());
		}
		ComposeText();
		if (CreateCover()) {
			DestroySplash();
		} else {
			CreateOverlay(game);
		}
	}

	void CALLBACK OnWindowShow(HWINEVENTHOOK, DWORD, HWND a_hwnd, LONG a_object, LONG a_child, DWORD, DWORD)
	{
		if (!a_hwnd || a_object != OBJID_WINDOW || a_child != CHILDID_SELF) return;
		if (Startup::IsDialog(a_hwnd)) {
			Status::startupDialog = true;
		} else if (!game) {
			AttachGameWindow();
		}
	}

	void Tick()
	{
		if (idle) {
			LoadTick();
			return;
		}
		// Решение окончательное: не накрываем диалог повторно и не ждём iLingerSeconds.
		const bool dialog = Status::startupDialog || (game && IsWindow(game) && !IsWindowEnabled(game)) ||
			(!showHook && Startup::ProcessDialog(GetForegroundWindow()));
		if (dialog) {
			closing = true;
			Status::done = true;
			shaderLog.Close();
			logger::info("[{:6.1f} s] Startup overlay dismissed for dialog", Status::Uptime());
			spdlog::default_logger()->flush();
		}
		static int ticks = 0;
		++ticks;
		if (ticks % 10 == 1) {
			Sampler::RefreshModules();
		}

		if (!closing) {
			if (const auto id = Status::mainThread.load(); id && id != mainSampler.Id()) {
				mainSampler.Open(id);
			}
			if (const auto id = Status::dataThread.load(); id && id != Status::mainThread && id != dataSampler.Id()) {
				dataSampler.Open(id);
			}
			// Each sample stands for the time since the last one, at most 0.5 s when the overlay thread was held up.
			const double now = Status::Uptime();
			const double step = sampledAt > 0 ? std::min(now - sampledAt, 0.5) : 0.1;
			sampledAt = now;
			const auto mainLabel = mainSampler.Sample();
			mainBusy.Add(mainLabel);
			mainBusy.Log("main");
			mainTime.Add(mainLabel, now, step);
			if (dataSampler.Id()) {
				bool       skse = false;
				const auto data = dataSampler.Sample(&skse);
				dataBusy.Add(data);
				dataBusy.Log("data");
				if (!Status::dataLoaded) {
					dataTime.Add(data, now, step);
					if (skse) {
						Status::DataLoadedSent(now, data.empty() ? "a sample"s : "a sample in " + data);
					}
					if (Status::dataLoadedSentAt > 0) {
						handlerTime.Add(data, now, step);
					}
				}
			}
			if (ticks % 5 == 1 && Status::postLoad && GetModuleHandleW(L"CommunityShaders.dll")) {
				static const auto path = [] {
					const auto dir = logger::log_directory();
					return dir ? *dir / L"CommunityShaders.log" : std::filesystem::path{};
				}();
				shaderLog.Poll(path, shaderStartup);
			}
			const bool wasWaiting = shaderStartup.Waiting();
			const bool waiting = shaderStartup.Update(now, Status::dataLoadedSentAt > 0 && !Status::dataLoaded,
				dataBusy.shown == "CommunityShaders.dll", now - dataBusy.since);
			if (wasWaiting != waiting) {
				logger::info("[{:6.1f} s] CS shader wait {}, ordinary startup clock {:.1f} s",
					now, waiting ? "started" : "ended", shaderStartup.Elapsed(now));
			}

			// Меню STB готово после первого кадра или штатного fallback, а не при самом открытии MainMenu.
			const bool dataLoaded = Status::dataLoaded;
			const bool gameReady = dataLoaded && Status::mainMenu;
			const bool ready = gameReady && StbMenuReady();
			if (gameReady && !ready && menuWait.since < 0) {
				logger::info("[{:6.1f} s] Waiting for STB menu", now);
			}
			const bool timeout = dataLoaded && !ready && menuWait.Expired(now, Status::dataLoadedAt, gameReady);
			if (ready || timeout) {
				closeFrom = Progress(false);
				closing = true;
				startupTimedOut = !ready;
				readyAt = Status::Uptime();
				Status::done = true;
				std::uint32_t                 plugins;
				std::vector<Status::Activity> activities;
				{
					std::scoped_lock l{ Status::shared.lock };
					plugins = static_cast<std::uint32_t>(Status::shared.loaded.size());
					activities = Status::shared.activities;
				}
				if (ready) {
					logger::info("[{:6.1f} s] {} ({} plugins)", readyAt,
						menuWait.since >= 0 ? "STB menu ready, startup finished" : "Main menu up, startup finished", plugins);
				} else {
					logger::warn("[{:6.1f} s] {} ({} plugins)", readyAt,
						gameReady ? "STB menu readiness timed out, closing" :
						            "No main menu 180 s after kDataLoaded, closing", plugins);
				}
				std::ranges::sort(activities, {}, &Status::Activity::firstAt);
				for (const auto& a : activities) {
					logger::info("  {} loading {}: {} files, {:.1f}-{:.1f} s", a.owner.empty() ? "unattributed"s : a.owner, a.noun,
						a.count, a.firstAt, a.lastAt);
				}
				logger::info("Sampled time by the plugin or game code running, system DLLs skipped:");
				mainTime.Log("main thread");
				dataTime.Log("data thread until kDataLoaded");
				handlerTime.Log("data thread in kDataLoaded handlers before SkyLine's");
				if (ready && !shaderStartup.HadCompilation()) {
					gameEstimate.Close(readyAt);
					Status::SaveState({ .plugins = plugins, .seconds = readyAt, .window = windowAt, .files = scanFiles,
						.splash = { splashEstimate.entered[1], splashEstimate.entered[2] },
						.game = { gameEstimate.entered[1], gameEstimate.entered[2], gameEstimate.entered[3] }, .stages = windowAt > 0 });
				} else if (ready) {
					logger::info("[{:6.1f} s] Shader compilation detected; keeping previous startup timing history", readyAt);
				}
				shaderLog.Close();
				spdlog::default_logger()->flush();
			}
		} else if (dialog || startupTimedOut || Status::Uptime() - readyAt > settings.lingerSeconds) {
			DestroyCover();
			DestroySplash();
			if (showHook) {
				UnhookWinEvent(showHook);
				showHook = nullptr;
			}
			std::vector<std::uint32_t>().swap(sourcePixels);
			std::vector<std::uint32_t>().swap(coverPixels);
			if (window) {
				DestroyWindow(window);
				window = nullptr;
			}
			if (settings.loadingScreens) {
				idle = true;
				Frame::ShowDuringLoad(false);
				logger::info("[{:6.1f} s] Startup status closed, waiting for loading screens", Status::Uptime());
				return;
			}
			KillTimer(nullptr, timer);
			Frame::Stop();
			PostQuitMessage(0);
			return;
		}

		if (game && !IsWindow(game)) {
			DestroyCover();
			window = nullptr;
			game = nullptr;
		}
		if (!game) {
			AttachGameWindow();
		}
		// The splash stays until its bar has filled up.
		if (splash && windowAt && Status::Uptime() - windowAt > FinishSeconds) {
			DestroySplash();
		}

		const auto oldHead = head;
		const auto oldDetail = detail;
		ComposeText();
		// The text is fixed once startup is done, but the bar still fills up then.
		static double drawnSplash = -1, drawnGame = -1;
		const double  splashProgress = Progress(true);
		const double  gameProgress = Progress(false);
		const bool    changed = head != oldHead || detail != oldDetail || splashProgress != drawnSplash || gameProgress != drawnGame;
		drawnSplash = splashProgress;
		drawnGame = gameProgress;
		if (gameCover) {
			if (UpdateCover(changed)) {
				return;  // DirectX и его хуки не нужны, пока заставка закрывает окно.
			}
			DestroyCover();
			CreateOverlay(game);
		}
		RECT now{};
		if (game) {
			GetClientRect(game, &now);
		}
		if (game && !hooked) {
			hooked = Frame::TryHook();
		}
		// The game is presenting frames: draw into them instead of the child window (which they would cover).
		const double last = Frame::LastPresent();
		const bool   nowPresenting = last > 0 && Status::Uptime() - last < 2.0;  // hitches of a second are normal
		if (nowPresenting != presenting) {
			presenting = nowPresenting;
			// Wine's Wayland driver keeps showing a child brought back over frames, even after it is hidden and destroyed.
			const bool stayHidden = !presenting && GetModuleHandleW(L"winewayland.drv") != nullptr;
			logger::info("[{:6.1f} s] Game {}, status {}", Status::Uptime(), presenting ? "presenting frames" : "stopped presenting",
				presenting ? "drawn into frames" : stayHidden ? "stays in the last frame" : "in window");
			if (window && !stayHidden) {
				ShowWindow(window, presenting ? SW_HIDE : SW_SHOWNA);
			}
		}
		if (splash && changed) {
			InvalidateRect(splash, nullptr, FALSE);
		}
		if (presenting) {
			if (changed || !EqualRect(&now, &gameRect)) {
				gameRect = now;
				PublishFrame();
			}
		} else if (window && (changed || !EqualRect(&now, &gameRect))) {
			gameRect = now;
			Layout();
			InvalidateRect(window, nullptr, FALSE);
		}
	}

	void Run()
	{
		// Physical pixels on any DPI (Proton is often 120-144 dpi), looked up by name since this SDK config hides the Win10 API.
		using SetContext_t = HANDLE(WINAPI*)(HANDLE);
		if (const auto set = reinterpret_cast<SetContext_t>(
				GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"))) {
			set(reinterpret_cast<HANDLE>(-4));  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
		}
		// SkyrimSE.exe is DPI unaware, without mixed hosting Windows forces the child window to that too and stretches it.
		using SetHosting_t = int(WINAPI*)(int);
		if (const auto hosting = reinterpret_cast<SetHosting_t>(
				GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiHostingBehavior"))) {
			hosting(1);  // DPI_HOSTING_BEHAVIOR_MIXED
		}
		const auto dc = GetDC(nullptr);
		const int  dpi = GetDeviceCaps(dc, LOGPIXELSY);
		ReleaseDC(nullptr, dc);
		scalePct = settings.dpiScaling ? std::clamp(dpi * 100 / 96, 100, 400) : 100;

		const auto font = [](int a_px, int a_weight) {
			return CreateFontW(-Px(a_px), 0, 0, 0, a_weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
				CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, settings.font.c_str());
		};
		headFont = font(settings.fontSize, FW_SEMIBOLD);
		detailFont = font(settings.fontSize * 13 / 16, FW_NORMAL);
		if (const auto screen = GetDC(nullptr)) {
			const auto previous = SelectObject(screen, headFont);
			wchar_t    used[LF_FACESIZE]{};
			GetTextFaceW(screen, static_cast<int>(std::size(used)), used);
			SelectObject(screen, previous);
			ReleaseDC(nullptr, screen);
			const auto name = SKSE::stl::utf16_to_utf8(used).value_or("?"s);
			if (_wcsicmp(used, settings.font.c_str()) == 0) {
				logger::info("Font: {}", name);
			} else {
				const auto asked = SKSE::stl::utf16_to_utf8(settings.font).value_or("?"s);
				if (settings.font == Overlay::Settings{}.font) {
					logger::info("Font {} isn't installed, the system used {} instead", asked, name);
				} else {
					logger::warn("Font {} isn't installed, the system used {} instead", asked, name);
				}
			}
		}
		// The dragon icon in SkyrimSE.exe's own resources (group 101, 256 px), so the mod ships no artwork.
		logo = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), IMAGE_ICON, Px(150), Px(150), LR_DEFAULTCOLOR));

		WNDCLASSEXW wc{ sizeof(wc) };
		wc.lpfnWndProc = WndProc;
		wc.hInstance = GetModuleHandleW(nullptr);
		wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
		wc.lpszClassName = ClassName;
		RegisterClassExW(&wc);

		const double historyTotal = std::isfinite(Status::last.seconds) && Status::last.seconds > 0 ? Status::last.seconds : 0.0;
		// Если в старой истории есть только общее время, делим его между двумя частями запуска.
		const double historyWindow = Status::last.window > 0 && Status::last.window < historyTotal ? Status::last.window : historyTotal / 2;
		const double splashMarks[] = { 0, Status::last.splash[0], Status::last.splash[1], historyWindow };
		splashEstimate.Init(splashMarks, Status::last.stages, { 1, 1, static_cast<int>(std::size(Status::scanFolders)) });
		const double gameMarks[] = { historyWindow, Status::last.game[0], Status::last.game[1], Status::last.game[2], historyTotal };
		gameEstimate.Init(gameMarks, Status::last.stages, { 1, 1, 1, 1 });

		logger::info("[{:6.1f} s] Overlay thread started (dpi {}, stage ends {} splash {:.2f} {:.2f} game {:.2f} {:.2f} {:.2f})",
			Status::Uptime(), dpi, Status::last.stages ? "from last start" : "in equal steps", splashEstimate.end[0],
			splashEstimate.end[1], gameEstimate.end[0], gameEstimate.end[1], gameEstimate.end[2]);
		ComposeText();
		// Wine's Wayland driver makes the game window a popup of the active window, and destroying that parent ends the Wayland connection and the game.
		// So there the splash has to be gone before the game creates its window.
		const bool waylandDriver = GetModuleHandleW(L"winewayland.drv") != nullptr;
		std::string otherSplash;
		bool        showSplash = settings.splash && !FindGameWindow(&otherSplash);
		// Another plugin's splash is already up, two splashes would cover each other.
		if (Status::startupDialog) showSplash = false;
		if (showSplash && !otherSplash.empty()) {
			logger::info("[{:6.1f} s] Another splash is up ({}), no splash", Status::Uptime(), otherSplash);
			showSplash = false;
		}
		if (showSplash && waylandDriver && !Status::HookGameWindow()) {
			logger::warn("Wine's Wayland driver is in use and the game window can't be hooked, no splash");
			showSplash = false;
		}
		const bool com = (showSplash || settings.gameSplash) && SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
		if (showSplash || settings.gameSplash) LoadSource();
		if (showSplash) {
			const auto limit = SplashLimit();
			picture = LoadPicture({ limit.cx - 2, limit.cy - 2 }, pictureSize);
			CreateSplash();
			if (waylandDriver) hookedSplash = splash;
		}
		if (settings.gameSplash && !waylandDriver) {
			// Предзагрузка подходящего фона до появления окна. ResizeCover перепроверяет реальные размеры.
			const auto monitor = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
			MONITORINFO mi{ sizeof(mi) };
			if (GetMonitorInfoW(monitor, &mi)) {
				LoadCoverSource(mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top);
			}
			// Событие видимости вместо ожидания очередного 100-мс тика; тик остается fallback.
			showHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, OnWindowShow,
				GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNTHREAD);
			AttachGameWindow();
		} else {
			std::vector<std::uint32_t>().swap(sourcePixels);
		}
		// With a timer proc, so ticks go on inside any modal loop of the thread.
		timer = SetTimer(nullptr, 0, TickMs, [](HWND, UINT, UINT_PTR, DWORD) { Tick(); });

		MSG msg;
		while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
			DispatchMessageW(&msg);
		}
		if (showHook) UnhookWinEvent(showHook);
		DestroyCover();
		if (com) CoUninitialize();
		DeleteObject(headFont);
		DeleteObject(detailFont);
		if (logo) {
			DestroyIcon(logo);
		}
		if (picture) {
			DeleteObject(picture);
		}
		UnregisterClassW(ClassName, GetModuleHandleW(nullptr));
		logger::info("[{:6.1f} s] Overlay closed", Status::Uptime());
		spdlog::default_logger()->flush();
	}
}

namespace Overlay
{
	void CloseSplash()
	{
		// Only the overlay thread can destroy it. The timeout keeps the game from hanging here.
		if (const auto s = hookedSplash.exchange(nullptr)) {
			DWORD_PTR result = 0;
			const auto sent = SendMessageTimeoutW(s, CloseSplashMsg, 0, 0, SMTO_NORMAL, 2000, &result);
			logger::info("[{:6.1f} s] Splash closed before the game window{}", Status::Uptime(), sent ? "" : " timed out");
		}
	}

	void Start(const Settings& a_settings)
	{
		settings = a_settings;
		std::thread(Run).detach();
	}
}
