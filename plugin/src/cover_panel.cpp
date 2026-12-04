#include "cover_panel.h"

#include <algorithm>
#include <cmath>

namespace
{
	constexpr COLORREF Track = RGB(43, 56, 67);
	constexpr COLORREF Label = RGB(159, 179, 198);
	constexpr COLORREF Detail = RGB(176, 184, 191);
	constexpr COLORREF Time = RGB(142, 156, 168);

	COLORREF Mix(COLORREF a, COLORREF b, int percent)
	{
		const auto channel = [percent](int x, int y) { return (x * (100 - percent) + y * percent) / 100; };
		return RGB(channel(GetRValue(a), GetRValue(b)), channel(GetGValue(a), GetGValue(b)), channel(GetBValue(a), GetBValue(b)));
	}

	void DrawProgress(HDC dc, const RECT& rect, COLORREF color, double progress)
	{
		const auto brush = CreateSolidBrush(Track);
		FillRect(dc, &rect, brush);
		DeleteObject(brush);
		const LONG end = rect.left + static_cast<LONG>((rect.right - rect.left) * std::clamp(progress, 0.0, 1.0));
		if (end <= rect.left) return;
		const auto vertex = [](LONG x, LONG y, COLORREF c) -> TRIVERTEX {
			return { x, y, static_cast<COLOR16>(GetRValue(c) << 8), static_cast<COLOR16>(GetGValue(c) << 8),
				static_cast<COLOR16>(GetBValue(c) << 8), 0 };
		};
		TRIVERTEX vertices[] = { vertex(rect.left, rect.top, Mix(color, RGB(32, 63, 87), 45)),
			vertex(end, rect.bottom, Mix(color, RGB(242, 255, 255), 35)) };
		GRADIENT_RECT gradient{ 0, 1 };
		GradientFill(dc, vertices, 2, &gradient, 1, GRADIENT_FILL_RECT_H);
	}

	void DrawLine(HDC dc, HFONT font, RECT rect, std::wstring_view text, COLORREF color, UINT align, int shadow)
	{
		if (text.empty()) return;
		const auto old = SelectObject(dc, font);
		const UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | align;
		if (shadow) {
			RECT shifted{ rect.left + shadow, rect.top + shadow, rect.right, rect.bottom };
			SetTextColor(dc, RGB(0, 0, 0));
			DrawTextW(dc, text.data(), static_cast<int>(text.size()), &shifted, flags);
		}
		SetTextColor(dc, color);
		DrawTextW(dc, text.data(), static_cast<int>(text.size()), &rect, flags);
		SelectObject(dc, old);
	}
}

namespace CoverPanel
{
	Geometry Layout(SIZE viewport, const Overlay::Settings& settings)
	{
		const int w = viewport.cx, h = viewport.cy;
		if (w <= 0 || h <= 0) return {};
		const double scale = std::min(w / 1920.0, h / 1080.0);
		const auto px = [scale](double value) { return std::max(1, static_cast<int>(std::lround(value * scale))); };
		const auto offset = [scale](long value) { return static_cast<int>(std::lround(value * scale)); };
		const int marginX = static_cast<int>(w * 0.032), marginY = static_cast<int>(h * 0.12);
		const int available = std::max(1, w - 2 * marginX);
		const int width = settings.barLength ? std::min(available, px(settings.barLength)) : available;
		Geometry g;
		g.headPx = px(settings.fontSize * 22.0 / 16.0);
		g.smallPx = px(settings.fontSize * 15.0 / 16.0);
		g.shadowPx = settings.textShadow ? px(2) : 0;
		const int headerH = g.smallPx + px(5), trackH = px(settings.barHeight);
		const int stageH = g.headPx + px(5), detailH = g.smallPx + px(4);
		const int height = settings.barOnly ? trackH : headerH + px(12) + trackH + px(19) + stageH +
			(settings.showDetail ? px(4) + detailH : 0);
		const auto place = [](int room, int size, long anchor, int margin, int delta) {
			const int p = anchor == 0 ? margin : anchor == 1 ? (room - size) / 2 : room - size - margin;
			return std::clamp(p + delta, 0, std::max(0, room - size));
		};
		const int x = place(w, width, settings.anchor.x, marginX, offset(settings.offset.x));
		const int y = place(h, height, settings.anchor.y, marginY, offset(settings.offset.y));
		g.bounds = { x, y, x + width, y + height };
		if (settings.barOnly) {
			g.track = g.bounds;
			return g;
		}
		g.header = { x, y, x + width, y + headerH };
		const int barY = g.header.bottom + px(12);
		g.track = { x, barY, x + width, barY + trackH };
		const int stageY = g.track.bottom + px(19);
		g.stage = { x, stageY, x + width, stageY + stageH };
		if (settings.showDetail) g.detail = { x, g.stage.bottom + px(4), x + width, g.bounds.bottom };
		return g;
	}

	Renderer::~Renderer() { Reset(); }

	void Renderer::Reset()
	{
		for (auto* font : { &stageFont, &smallFont, &labelFont }) {
			if (*font) DeleteObject(*font);
			*font = nullptr;
		}
		headPx = smallPx = 0;
	}

	void Renderer::SetFonts(const Geometry& g, const Overlay::Settings& settings)
	{
		if (headPx == g.headPx && smallPx == g.smallPx) return;
		Reset();
		const auto make = [&](int height, int weight) {
			return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
				CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, settings.font.c_str());
		};
		stageFont = make(g.headPx, FW_SEMIBOLD);
		smallFont = make(g.smallPx, FW_NORMAL);
		labelFont = make(g.smallPx, FW_SEMIBOLD);
		headPx = g.headPx;
		smallPx = g.smallPx;
	}

	void Renderer::Draw(HDC dc, const Geometry& g, const Overlay::Settings& settings,
		std::wstring_view stage, std::wstring_view detail, double progress)
	{
		if (g.bounds.right <= g.bounds.left || g.bounds.bottom <= g.bounds.top) return;
		DrawProgress(dc, g.track, settings.barColor, progress);
		if (settings.barOnly) return;
		SetFonts(g, settings);
		const auto saved = SaveDC(dc);
		IntersectClipRect(dc, g.bounds.left, g.bounds.top, g.bounds.right, g.bounds.bottom);
		SetBkMode(dc, TRANSPARENT);
		const auto separator = detail.find(L" · ");
		const auto timing = detail.substr(0, separator);
		const auto description = separator == std::wstring_view::npos ? std::wstring_view{} : detail.substr(separator + 3);
		RECT label = g.header, time = g.header;
		if (settings.showDetail) {
			label.right = g.header.left + (g.header.right - g.header.left) * 45 / 100;
			time.left = label.right;
		}
		const int previousExtra = SetTextCharacterExtra(dc, std::max(1, g.smallPx / 10));
		DrawLine(dc, labelFont, label, L"ЗАПУСК STB", Label, DT_LEFT, g.shadowPx);
		SetTextCharacterExtra(dc, previousExtra);
		if (settings.showDetail) DrawLine(dc, smallFont, time, timing, Time, DT_RIGHT, g.shadowPx);
		DrawLine(dc, stageFont, g.stage, stage, settings.textColor, DT_LEFT, g.shadowPx);
		if (settings.showDetail) DrawLine(dc, smallFont, g.detail, description, Detail, DT_LEFT, g.shadowPx);
		RestoreDC(dc, saved);
	}
}
