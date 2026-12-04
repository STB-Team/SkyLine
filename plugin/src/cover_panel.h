#pragma once

#include <Windows.h>
#include <filesystem>
#include <string>
#include <string_view>

#include "overlay.h"

namespace CoverPanel
{
	struct Geometry
	{
		RECT bounds{}, header{}, track{}, stage{}, detail{};
		int headPx{}, smallPx{}, shadowPx{};
	};

	// Масштаб интерфейса привязан к видимой области, а не к ширине ультраширокого экрана.
	Geometry Layout(SIZE a_viewport, const Overlay::Settings& a_settings);

	class Renderer
	{
	public:
		Renderer() = default;
		Renderer(const Renderer&) = delete;
		Renderer& operator=(const Renderer&) = delete;
		~Renderer();
		void Reset();
		void Draw(HDC a_dc, const Geometry& a_layout, const Overlay::Settings& a_settings,
			std::wstring_view a_stage, std::wstring_view a_detail, double a_progress);

	private:
		void SetFonts(const Geometry& a_layout, const Overlay::Settings& a_settings);
		HFONT stageFont{}, smallFont{}, labelFont{};
		int headPx{}, smallPx{};
	};
}
