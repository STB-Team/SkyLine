#pragma once

#include <cstddef>
#include <cstdint>

namespace Startup
{
	// Свежий распознанный кадр продлевает захват. Отсутствие карточки после
	// первого успешного кадра тоже должно переключать заставку на нативную область.
	struct ShaderCardWatch
	{
		double lastVisibleAt;
		bool seen = false;

		bool Observe(double now, bool freshCard)
		{
			if (!freshCard) return false;
			lastVisibleAt = now;
			const bool first = !seen;
			seen = true;
			return first;
		}

		[[nodiscard]] bool Expired(double now) const { return now - lastVisibleAt >= 1.0; }
	};

	struct CardMaskResult { bool blackBackdrop, changed, visible; };

	// У карточки CS почти чёрный внешний фон; сама карточка имеет непрозрачную тёмную подложку.
	// Сохраняем всю ширину карточки в каждой строке, включая чёрные пиксели внутри неё.
	inline CardMaskResult MaskShaderCard(const std::uint32_t* source, std::size_t stride, std::uint32_t* output, int w, int h)
	{
		const auto dark = [](std::uint32_t pixel) {
			return (pixel & 0xff) <= 4 && ((pixel >> 8) & 0xff) <= 4 && ((pixel >> 16) & 0xff) <= 4;
		};
		if (w <= 0 || h <= 0) return {};
		// Не переносим обычную сцену/меню, если CS уже перестал рисовать на чёрном кадре.
		int border = 0;
		for (int x = 0; x < w; ++x) border += !dark(source[std::size_t(h - 1) * stride + x]);
		for (int y = 0; y < h; ++y) border += !dark(source[std::size_t(y) * stride + w - 1]);
		const bool blackBackdrop = border * 20 <= w + h;
		CardMaskResult result{ blackBackdrop, false, false };
		for (int y = 0; y < h; ++y) {
			const auto row = source + std::size_t(y) * stride;
			auto target = output + std::size_t(y) * w;
			int left = w, right = -1;
			if (blackBackdrop) {
				const int gap = w / 100 + 1;
				for (int x = 0; x < w; ++x) {
					if (!dark(row[x])) {
						if (left == w) left = x;
						right = x;
					} else if (right >= 0 && x - right > gap) {
						break;
					}
				}
				// Отбрасываем отдельные точки и объекты, не прилегающие к левой колонке индикаторов.
				if (left > w / 8 || right - left + 1 < w / 12) { left = w; right = -1; }
			}
			for (int x = 0; x < w; ++x) {
				const auto pixel = x >= left && x <= right ? row[x] | 0xff000000u : 0u;
				result.changed |= target[x] != pixel;
				result.visible |= pixel != 0;
				target[x] = pixel;
			}
		}
		return result;
	}
}
