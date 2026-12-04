#pragma once

#include <algorithm>
#include <cstdint>

namespace StartupArt
{
	// Диапазон 21:9 совпадает с STB::DisplayGeometry::Classify.
	constexpr bool IsWide(int a_width, int a_height) noexcept
	{
		return a_width > 0 && a_height > 0 && 4LL * a_width >= 9LL * a_height && 2LL * a_width <= 5LL * a_height;
	}

	struct Crop
	{
		int x, y, width, height;
	};

	// Сохраняем пропорции изображения, заполняя весь viewport (center cover).
	constexpr Crop Cover(int a_sourceWidth, int a_sourceHeight, int a_width, int a_height) noexcept
	{
		const int w = static_cast<int>(std::clamp<std::int64_t>(1LL * a_sourceHeight * a_width / a_height, 1, a_sourceWidth));
		const int h = static_cast<int>(std::clamp<std::int64_t>(1LL * a_sourceWidth * a_height / a_width, 1, a_sourceHeight));
		return { (a_sourceWidth - w) / 2, (a_sourceHeight - h) / 2, w, h };
	}
}
