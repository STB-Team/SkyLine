#pragma once

#include <algorithm>
#include <charconv>
#include <optional>
#include <string_view>

namespace Startup
{
	enum class NativeStage { Inactive, Compiling, Waiting, Water };

	// CS 2.0.x пишет статистику долгих задач в INFO; это не непрерывный счётчик.
	// Disk cache info пишется после ожидания основной очереди, до DataLoaded остальных features.
	struct ShaderStartup
	{
		void Observe(std::string_view line)
		{
			if (line.find("[Unified Water] Load order or plugin version changed, regenerating flowmap and caches") != line.npos ||
				line.find("[Unified Water] [Cache] Starting async disk cache build") != line.npos) waterBuilding = true;
			if (line.find("[Unified Water] [Cache] Disk caches generated") != line.npos) waterBuilding = false;
			if (line.find("Disk cache outdated:") != line.npos || line.find("Deleted disk cache") != line.npos) {
				invalidated = true;
			}
			if (line.find("Saved disk cache info") != line.npos) {
				cacheWritten = true;
			}
			if (line.find("[ShaderTiming]") == line.npos) return;
			constexpr std::string_view marker = "| remaining=";
			const auto pos = line.find(marker);
			if (pos == line.npos) return;
			line.remove_prefix(pos + marker.size());
			unsigned count{};
			const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), count);
			if (error != std::errc{} || end == line.data()) return;
			remaining = count;
			observed = true;
		}

		// Пока CS блокирует kDataLoaded, остальная загрузка на этом потоке не продвигается.
		// При отсутствии записи о конкретной задаче используем инвалидацию кэша и устойчивый образец CS.
		bool Update(double now, bool insideDataLoaded, bool csBusy, double busySeconds)
		{
			const bool queued = remaining.value_or(0) > 0;
			const bool likely = !remaining && invalidated && busySeconds >= 2.0;
			const bool wait = insideDataLoaded && csBusy && !cacheWritten && (queued || likely);
			if (wait && !pause) {
				pause = now;
				observed = true;
			} else if (!wait && pause) {
				excluded += now - *pause;
				pause.reset();
			}
			return wait;
		}

		[[nodiscard]] bool Waiting() const { return pause.has_value(); }
		[[nodiscard]] bool HadCompilation() const { return observed; }
		[[nodiscard]] double Elapsed(double now) const { return (pause ? *pause : now) - excluded; }
		[[nodiscard]] NativeStage CoverStage(bool dataLoaded, bool mainMenu) const
		{
			// Геометрия окна меняется при появлении подсказки ESC и при генерации воды.
			if (dataLoaded || mainMenu) return NativeStage::Inactive;
			if (Waiting()) return NativeStage::Waiting;
			if (!cacheWritten && remaining.value_or(0) > 0) return NativeStage::Compiling;
			return waterBuilding ? NativeStage::Water : NativeStage::Inactive;
		}

	private:
		bool invalidated = false;
		bool cacheWritten = false;
		bool waterBuilding = false;
		bool observed = false;
		std::optional<unsigned> remaining;
		std::optional<double> pause;
		double excluded = 0;
	};

	struct ShaderCardArea { int width, height; };
	// CS status overlays draw in the upper-left of the game client; scale with height, not ultrawide width.
	constexpr ShaderCardArea NativeShaderArea(int width, int height)
	{
		return { std::min(width / 2, std::max(1, height * 720 / 1080)),
			std::min(height / 2, std::max(1, height * 300 / 1080)) };
	}
}
