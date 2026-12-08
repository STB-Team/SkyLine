#include "shader_card.h"
#include <algorithm>
#include <cassert>
#include <fstream>
#include <string>
#include <vector>

namespace
{
	void TestCaptureWatch()
	{
		// Реальный запуск: очередь уже компилируется, но игра еще не отдала кадр.
		Startup::ShaderCardWatch early{ 36.6 };
		assert(!early.Observe(37.7, false));
		assert(!early.ShouldReveal(37.7, false, false));
		assert(!early.ShouldReveal(37.7, true, false));
		assert(!early.ShouldReveal(39.3, false, false));
		// После начала блокирующего ожидания даем захвату получить карточку.
		Startup::ShaderCardWatch waiting{ 39.3 };
		assert(!waiting.ShouldReveal(39.5, false, true));
		assert(waiting.Observe(39.5, true));
		assert(!waiting.ShouldReveal(40.0, false, true));
		// Если захват действительно не работает во время ожидания, резервный путь остается.
		Startup::ShaderCardWatch missing{ 20.0 };
		assert(!missing.Observe(20.5, false) && !missing.ShouldReveal(20.5, false, true));
		assert(!missing.Observe(21.0, false) && missing.ShouldReveal(21.0, false, true) && !missing.seen);
		assert(missing.ShouldReveal(20.1, true, true));

		Startup::ShaderCardWatch lost{ 30.0 };
		assert(lost.Observe(30.25, true));
		assert(!lost.Observe(35.0, true) && !lost.ShouldReveal(35.0, false, false));
		assert(!lost.Observe(35.5, false) && !lost.ShouldReveal(35.5, false, false));
		assert(!lost.Observe(35.75, true) && !lost.ShouldReveal(36.0, false, false));
		assert(!lost.Observe(36.75, false) && lost.ShouldReveal(36.75, false, false) && lost.seen);
	}

	void TestMask()
	{
		constexpr int w = 720, h = 300, stride = 736;
		std::vector<std::uint32_t> src(stride * h), out(w * h);
		Startup::CardShape shape;
		const auto fill = [&](int l, int t, int r, int b, std::uint32_t color) {
			for (int y = t; y < b; ++y) std::fill(src.begin() + y * stride + l, src.begin() + y * stride + r, color);
		};
		fill(10, 10, 590, 237, 0x001b1c20);
		fill(20, 30, 25, 31, 0);  // Чёрный пиксель внутри карточки остается непрозрачным.
		src[40 * stride + 699] = 0x00ff0000;  // Отдельный пиксель вне карточки не должен расширять маску.
		auto result = Startup::MaskShaderCard(src.data(), stride, out.data(), w, h, shape);
		assert(result.blackBackdrop && result.changed && result.visible);
		assert((shape == Startup::CardShape{ { 10, 10, 590, 237 } }));
		assert(out[0] == 0 && out[10 * w + 10] == 0xff1b1c20 && out[30 * w + 22] == 0xff000000);
		assert(out[40 * w + 699] == 0 && out[40 * w + 600] == 0 && out[237 * w + 10] == 0);
		assert(!Startup::MaskShaderCard(src.data(), stride, out.data(), w, h, shape).changed);

		// После компиляции основного набора появляется меньшая карточка и отдельная карточка воды.
		std::fill(src.begin(), src.end(), 0);
		fill(10, 10, 425, 118, 0x001b1c20);
		fill(10, 125, 366, 203, 0x00202020);
		result = Startup::MaskShaderCard(src.data(), stride, out.data(), w, h, shape);
		assert(result.changed && result.visible && out[15 * w + 500] == 0 && out[120 * w + 20] == 0);
		assert(out[150 * w + 20] == 0xff202020 && out[210 * w + 20] == 0);
		assert((shape == Startup::CardShape{ { 10, 10, 425, 118 }, { 10, 125, 366, 203 } }));

		// Контур скруглённой карточки не включает углы или пространство за правой границей.
		std::fill(src.begin(), src.end(), 0);
		fill(16, 10, 584, 14, 0x001b1c20);
		fill(10, 14, 590, 142, 0x001b1c20);
		fill(16, 142, 584, 146, 0x001b1c20);
		result = Startup::MaskShaderCard(src.data(), stride, out.data(), w, h, shape);
		assert(result.visible && (shape == Startup::CardShape{
			{ 16, 10, 584, 14 }, { 10, 14, 590, 142 }, { 16, 142, 584, 146 } }));
		Startup::CardShapeHistory history;
		history.Reset(h);
		assert(history.Observe(src.data(), stride, out.data(), w, h).visible);
		const auto measured = shape;

		std::fill(src.begin(), src.end(), 0x00233244);
		result = Startup::MaskShaderCard(src.data(), stride, out.data(), w, h, shape);
		assert(!result.blackBackdrop && result.changed && !result.visible);
		assert(shape.empty());
		assert(!history.Observe(src.data(), stride, out.data(), w, h).visible);
		assert(history.Last() == measured);
		history.Forget();
		assert(history.Last().empty());
		std::fill(src.begin(), src.end(), 0);
		fill(10, 10, 425, 118, 0x00202020);
		assert(history.Observe(src.data(), stride, out.data(), w, h).visible);
		assert((history.Last() == Startup::CardShape{ { 10, 10, 425, 118 } }));
		history.Reset(h * 2);
		assert(history.Last().empty());
		std::fill(src.begin(), src.end(), 0x00233244);
		assert(!history.Observe(src.data(), stride, out.data(), w, h).visible);
		assert(std::all_of(out.begin(), out.end(), [](auto p) { return p == 0; }));
		std::fill(src.begin(), src.end(), 0);
		result = Startup::MaskShaderCard(src.data(), stride, out.data(), w, h, shape);
		assert(result.blackBackdrop && !result.visible && !result.changed);
	}
}

int main(int argc, char** argv)
{
	TestMask();
	TestCaptureWatch();
	if (argc == 5) {
		const int w = std::stoi(argv[1]), h = std::stoi(argv[2]);
		std::vector<std::uint32_t> src(std::size_t(w) * h), out(src.size());
		std::ifstream input(argv[3], std::ios::binary);
		assert(input.read(reinterpret_cast<char*>(src.data()), static_cast<std::streamsize>(src.size() * sizeof(src[0]))));
		Startup::CardShape shape;
		const auto result = Startup::MaskShaderCard(src.data(), w, out.data(), w, h, shape);
		assert(result.blackBackdrop && result.visible);
		std::ofstream output(argv[4], std::ios::binary);
		assert(output.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size() * sizeof(out[0]))));
	}
}
