#include "cover_panel.h"

#include <cassert>
#include <cstdint>
#include <fstream>
#include <vector>

namespace
{
	Overlay::Settings Options()
	{
		Overlay::Settings s;
		s.anchor = { 2, 2 };
		s.barLength = 540;
		s.barHeight = 5;
		s.barColor = RGB(138, 159, 179);
		s.textColor = RGB(232, 232, 232);
		return s;
	}

	void Paint(HDC dc, SIZE size, CoverPanel::Renderer& renderer, const Overlay::Settings& s)
	{
		renderer.Draw(dc, CoverPanel::Layout(size, s), s, L"Подготовка игровых данных",
			L"22 с / ≈38 с · Загружаются текстуры · 512 файлов", 0.62);
		GdiFlush();
	}

	void TestPanel()
	{
		auto s = Options();
		CoverPanel::Renderer renderer;
		for (const SIZE size : { SIZE{1920,1080}, SIZE{3440,1440}, SIZE{3840,2160}, SIZE{640,360} }) {
			const auto g = CoverPanel::Layout(size, s);
			assert(g.bounds.right < size.cx && g.bounds.bottom < size.cy && g.bounds.left >= 0 && g.bounds.top >= 0);
			assert(g.bounds.right - g.bounds.left == 540 * size.cy / 1080);
			assert(g.header.bottom < g.track.top && g.track.bottom < g.stage.top && g.stage.bottom < g.detail.top);
			const auto dc = CreateCompatibleDC(nullptr);
			BITMAPINFO info{};
			info.bmiHeader = { sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB };
			void* pixels = nullptr;
			const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
			assert(dc && bitmap && pixels);
			const auto old = SelectObject(dc, bitmap);
			PatBlt(dc, 0, 0, size.cx, size.cy, BLACKNESS);
			Paint(dc, size, renderer, s);
			const auto y = (g.track.top + g.track.bottom) / 2;
			assert(GetPixel(dc, g.track.left, y) != RGB(43, 56, 67));
			assert(GetPixel(dc, g.track.right - 1, y) == RGB(43, 56, 67));
			assert(GetPixel(dc, g.bounds.left - 1, y) == RGB(0, 0, 0));
			bool stageVisible = false;
			for (LONG row = g.stage.top; row < g.stage.bottom && !stageVisible; ++row) {
				for (LONG col = g.stage.left; col < g.stage.right; ++col) {
					if (GetPixel(dc, col, row) != 0) { stageVisible = true; break; }
				}
			}
			assert(stageVisible);
			SelectObject(dc, old);
			DeleteObject(bitmap);
			DeleteDC(dc);
		}
		s.showDetail = false;
		const auto noDetail = CoverPanel::Layout({1920,1080}, s);
		assert(noDetail.detail.bottom == 0 && noDetail.bounds.bottom == noDetail.stage.bottom);
		s.barOnly = true;
		const auto bar = CoverPanel::Layout({1920,1080}, s);
		assert(EqualRect(&bar.bounds, &bar.track) && bar.bounds.bottom - bar.bounds.top == 5 && bar.stage.bottom == 0);
	}

	// Необязательный снимок нативной отрисовки на BMP-фоне, без запуска игры или окна.
	void Preview(const wchar_t* input, const wchar_t* output)
	{
		const auto bitmap = static_cast<HBITMAP>(LoadImageW(nullptr, input, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE | LR_CREATEDIBSECTION));
		BITMAP bm{};
		assert(bitmap && GetObjectW(bitmap, sizeof(bm), &bm));
		const SIZE size{bm.bmWidth,bm.bmHeight};
		const auto dc = CreateCompatibleDC(nullptr);
		const auto old = SelectObject(dc, bitmap);
		CoverPanel::Renderer renderer;
		Paint(dc, size, renderer, Options());
		SelectObject(dc, old);
		BITMAPINFO info{};
		info.bmiHeader = { sizeof(BITMAPINFOHEADER), size.cx, size.cy, 1, 32, BI_RGB };
		std::vector<std::uint32_t> pixels(std::size_t(size.cx)*size.cy);
		assert(GetDIBits(dc, bitmap, 0, size.cy, pixels.data(), &info, DIB_RGB_COLORS) == size.cy);
		BITMAPFILEHEADER file{};
		file.bfType = 0x4D42;
		file.bfOffBits = sizeof(file) + sizeof(info.bmiHeader);
		file.bfSize = file.bfOffBits + static_cast<DWORD>(pixels.size()*4);
		std::ofstream out(std::filesystem::path(output), std::ios::binary);
		out.write(reinterpret_cast<const char*>(&file), sizeof(file));
		out.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof(info.bmiHeader));
		out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()*4));
		assert(out.good());
		DeleteObject(bitmap);
		DeleteDC(dc);
	}
}

int wmain(int argc, wchar_t** argv)
{
	TestPanel();
	if (argc == 3) Preview(argv[1], argv[2]);
}
