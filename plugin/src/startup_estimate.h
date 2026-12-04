#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace Startup
{
	// Число файлов из истории — оценка, которая перестаёт быть пригодной, если файлов оказалось больше.
	inline double CountProgress(std::uint32_t a_count, std::uint32_t a_lastTotal)
	{
		return a_lastTotal && a_count <= a_lastTotal ? double(a_count) / a_lastTotal : -1.0;
	}

	// Прогноз времени и монотонный индикатор для одной части запуска.
	template <int N>
	struct Estimate
	{
		double end[N]{};
		double entered[N]{};
		double value = 0;

		void Init(const double (&a_marks)[N + 1], bool a_staged, const int (&a_steps)[N])
		{
			const double duration = a_marks[N] - a_marks[0];
			history = std::isfinite(duration) && duration > 0 ? duration : 0.0;
			const bool staged = a_staged && history > 0 && std::is_sorted(a_marks, a_marks + N + 1) &&
			                    std::all_of(a_marks, a_marks + N + 1, [](double a_t) { return std::isfinite(a_t); });
			int all = 0;
			for (const int s : a_steps) {
				all += s;
			}
			for (int s = 0, steps = 0; s < N; ++s) {
				steps += a_steps[s];
				seconds[s] = staged ? a_marks[s + 1] - a_marks[s] : history * a_steps[s] / all;
				end[s] = staged ? (a_marks[s + 1] - a_marks[0]) / history : double(steps) / all;
			}
		}

		bool HasHistory() const { return history > 0; }

		// a_done — доля работы по счётчику; отрицательное значение означает отсутствие счётчика.
		void Update(int a_stage, double a_now, double a_done = -1)
		{
			if (a_stage > stage) {
				for (int s = std::max(stage + 1, 1); s <= a_stage; ++s) {
					entered[s] = a_now;
				}
				if (a_stage > 0) {
					value = std::max(value, end[a_stage - 1]);
				}
			} else if (a_stage < stage) {
				// Например, после паузы загрузились ещё ESP: переход к подготовке данных был преждевременным.
				// Начало текущей стадии остаётся прежним, а следующие отметки будут записаны заново.
				for (int s = a_stage + 1; s < N; ++s) {
					entered[s] = 0;
				}
			}
			if (a_stage != stage) {
				stage = a_stage;
				from = std::min(value, end[stage]);
			}
			// Прошлый счётчик не гарантирует полноту работы; последнюю часть закрывает только смена стадии.
			counted = a_done >= 0 ? std::min(a_done, 0.95) : -1.0;
			const double done = counted >= 0 ? counted :
			                    seconds[stage] > 0 ? std::min(0.95, Elapsed(a_now) / seconds[stage]) : 0.0;
			value = std::max(value, from + (end[stage] - from) * done);
		}

		double Remaining(double a_now) const
		{
			if (stage == N) {
				return 0.0;
			}
			if (stage < 0) {
				return history;
			}
			double future = 0;
			for (int s = stage + 1; s < N; ++s) {
				future += seconds[s];
			}
			const double elapsed = Elapsed(a_now);
			const double previous = seconds[stage];
			// Даже после превышения прошлого времени у ещё активной стадии остаётся небольшой резерв.
			const double timeLeft = std::max(previous - elapsed, 0.05 * elapsed);
			if (counted <= 0) {
				return future + timeLeft;
			}
			// Смешиваем текущий темп с историческим (приоритет в четверть стадии).
			// Первые 10% работы ненадёжны, а короткая стадия может начаться между двумя замерами.
			const double rateLeft = (1.0 - counted) * (elapsed + 0.25 * previous) / (counted + 0.25);
			const double countLeft = std::lerp((1.0 - counted) * previous, rateLeft, std::min(1.0, elapsed / 0.5));
			return future + std::lerp(timeLeft, countLeft, std::min(1.0, counted / 0.1));
		}

		void Close(double a_end)
		{
			// Пропущенные стадии имеют нулевую длительность.
			for (int s = std::max(stage + 1, 1); s < N; ++s) {
				entered[s] = a_end;
			}
			stage = N;
			value = 1.0;
		}

	private:
		double Elapsed(double a_now) const { return std::max(0.0, a_now - entered[stage]); }

		double history = 0;
		double seconds[N]{};
		int    stage = -1;
		double from = 0;
		double counted = -1;
	};

	// Уже потраченное время замещает историю, прогнозируем только текущую и будущие стадии.
	template <int A, int B>
	std::optional<double> Total(double a_now, const Estimate<A>& a_splash, const Estimate<B>& a_game)
	{
		if (!a_splash.HasHistory() && !a_game.HasHistory()) {
			return std::nullopt;
		}
		return a_now + a_splash.Remaining(a_now) + a_game.Remaining(a_now);
	}
}
