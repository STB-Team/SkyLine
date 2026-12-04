#include "startup_estimate.h"

#include <cassert>
#include <cmath>

namespace
{
	using Startup::CountProgress;
	using Startup::Estimate;
	using Startup::Total;

	template <int A, int B>
	double Forecast(double a_now, const Estimate<A>& a_splash, const Estimate<B>& a_game)
	{
		const auto total = Total(a_now, a_splash, a_game);
		assert(total && std::isfinite(*total) && *total >= a_now);
		return *total;
	}

	void NoHistory()
	{
		Estimate<3> splash;
		Estimate<4> game;
		splash.Init({ 0, 0, 0, 0 }, false, { 1, 1, 8 });
		game.Init({ 0, 0, 0, 0, 0 }, false, { 1, 1, 1, 1 });
		splash.Update(2, 8, 0.3);
		assert(!Total(8, splash, game));
		splash.Close(10);
		game.entered[0] = 10;
		game.Update(1, 12);
		assert(!Total(12, splash, game));
	}

	void CompletedStagesAndLivePace()
	{
		Estimate<3> splash;
		Estimate<4> game;
		splash.Init({ 0, 10, 20, 30 }, true, { 1, 1, 8 });
		game.Init({ 30, 40, 60, 90, 100 }, true, { 1, 1, 1, 1 });
		splash.Update(0, 5);
		const auto baseline = Forecast(5, splash, game);
		assert(baseline == 100);
		splash.Update(1, 15);
		assert(Forecast(15, splash, game) > baseline);
		splash.Update(2, 18);
		assert(Forecast(18, splash, game) < baseline);
		splash.Close(21);
		game.entered[0] = 21;
		game.Update(0, 21);
		assert(Forecast(21, splash, game) == 91);
		game.Update(1, 25, 0);
		const auto beforeCount = Forecast(25, splash, game);
		game.Update(1, 27, 0.5);
		assert(Forecast(27, splash, game) < beforeCount);
		game.Update(1, 45, 0.5);
		assert(Forecast(45, splash, game) > beforeCount);
	}

	void OldHistoryWithoutStageTimes()
	{
		Estimate<3> splash;
		Estimate<4> game;
		splash.Init({ 0, 0, 0, 20 }, false, { 1, 1, 2 });
		game.Init({ 20, 0, 0, 0, 60 }, false, { 1, 1, 1, 1 });
		splash.Update(0, 0);
		assert(Forecast(0, splash, game) == 60);
		splash.Update(2, 3, 0);
		assert(Forecast(3, splash, game) < 60);
	}

	void ShortSkippedAndOverdueStages()
	{
		Estimate<3> splash;
		Estimate<4> game;
		splash.Init({ 0, 0.1, 0.1, 0.1 }, true, { 1, 1, 8 });
		game.Init({ 0.1, 0.1, 0.1, 0.1, 0.4 }, true, { 1, 1, 1, 1 });
		splash.Update(2, 0.02, 0.00001);
		splash.Update(2, 0.04, 0.00001);
		assert(Forecast(0.04, splash, game) < 1);
		splash.Update(2, 0.07, 0);
		assert(Forecast(0.07, splash, game) < 1);
		splash.Update(2, 0.08, 5);
		assert(Forecast(0.08, splash, game) < 1);
		splash.Close(0.09);
		game.entered[0] = 0.09;
		game.Update(3, 0.11);
		assert(Forecast(0.11, splash, game) < 1);
		assert(Forecast(200, splash, game) > 200);
		game.Close(200);
		assert(Forecast(200, splash, game) == 200);
	}

	void FileCountChange()
	{
		Estimate<3> splash;
		Estimate<4> game;
		splash.Init({ 0, 2, 5, 10 }, true, { 1, 1, 8 });
		game.Init({ 10, 15, 35, 45, 50 }, true, { 1, 1, 1, 1 });
		splash.Close(10);
		game.entered[0] = 10;
		game.Update(1, 12);
		game.Update(1, 14, CountProgress(1, 0));
		const auto withoutCount = Forecast(14, splash, game);
		game.Update(1, 14, CountProgress(80, 100));
		const auto beforeChange = Forecast(14, splash, game);
		const auto progress = game.value;
		assert(beforeChange < withoutCount);
		game.Update(1, 14, CountProgress(80, 200));
		assert(Forecast(14, splash, game) > beforeChange);
		assert(game.value >= progress);
		game.Update(1, 15, CountProgress(100, 100));
		const auto almostDone = Forecast(15, splash, game);
		game.Update(1, 15, CountProgress(101, 100));
		assert(Forecast(15, splash, game) > almostDone);
		assert(Forecast(200, splash, game) > 200);
	}

	void RegressingStage()
	{
		Estimate<3> splash;
		Estimate<4> game;
		splash.Init({ 0, 2, 5, 10 }, true, { 1, 1, 8 });
		game.Init({ 10, 15, 35, 45, 50 }, true, { 1, 1, 1, 1 });
		splash.Close(12);
		game.entered[0] = 12;
		game.Update(1, 14, 0.2);
		game.Update(2, 20);
		const auto provisional = Forecast(20, splash, game);
		const auto progress = game.value;
		game.Update(1, 22, 0.4);
		assert(game.entered[1] == 14);
		assert(game.value >= progress);
		assert(Forecast(22, splash, game) > provisional);
		game.Update(2, 24);
		assert(game.entered[2] == 24);
		game.Update(1, 25, 0.9);
		game.Close(27);
		assert(game.entered[1] == 14 && game.entered[2] == 27 && game.entered[3] == 27);
		assert(Forecast(27, splash, game) == 27);
	}
}

int main()
{
	NoHistory();
	CompletedStagesAndLivePace();
	OldHistoryWithoutStageTimes();
	ShortSkippedAndOverdueStages();
	FileCountChange();
	RegressingStage();
}
