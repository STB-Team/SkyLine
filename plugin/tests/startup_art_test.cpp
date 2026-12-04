#include "startup_art.h"
#include <cassert>

int main()
{
	using namespace StartupArt;
	for (const int w : { 1920, 2560, 3840 }) {
		const int h = w * 9 / 16;
		assert(!IsWide(w, h));
		const auto crop = Cover(3840, 2160, w, h);
		assert(crop.x == 0 && crop.y == 0 && crop.width == 3840 && crop.height == 2160);
	}
	assert(IsWide(2560, 1080));
	assert(IsWide(3440, 1440));
	assert(IsWide(3840, 1600));
	assert(IsWide(5120, 2160));
	assert(IsWide(9, 4) && IsWide(5, 2));
	assert(!IsWide(5120, 1440) && !IsWide(0, 0));
	const auto exact = Cover(5160, 2160, 3440, 1440);
	assert(exact.x == 0 && exact.y == 0 && exact.width == 5160 && exact.height == 2160);
	const auto narrower = Cover(5160, 2160, 2560, 1080);
	assert(narrower.x == 20 && narrower.y == 0 && narrower.width == 5120 && narrower.height == 2160);
	const auto wider = Cover(5160, 2160, 3840, 1600);
	assert(wider.x == 0 && wider.y == 5 && wider.width == 5160 && wider.height == 2150);
	const auto superWide = Cover(3840, 2160, 5120, 1440);
	assert(superWide.x == 0 && superWide.y == 540 && superWide.width == 3840 && superWide.height == 1080);
}
