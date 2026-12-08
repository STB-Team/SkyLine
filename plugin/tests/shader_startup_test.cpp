#include "shader_startup.h"
#include "shader_log.h"
#include <cassert>

using Startup::ShaderStartup;
using Startup::NativeStage;

void TestLiveLog()
{
	wchar_t dir[MAX_PATH]{}, name[MAX_PATH]{};
	assert(GetTempPathW(MAX_PATH, dir) && GetTempFileNameW(dir, L"sky", 0, name));
	const auto writer = CreateFileW(name, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
	assert(writer != INVALID_HANDLE_VALUE);
	const auto append = [&](std::string_view text) {
		DWORD written = 0;
		assert(WriteFile(writer, text.data(), static_cast<DWORD>(text.size()), &written, nullptr));
		assert(written == text.size() && FlushFileBuffers(writer));
	};
	Startup::ShaderLog log;
	ShaderStartup state;
	append("[ShaderTiming] Very slow 18850ms | queue_wait=256ms | remain");
	log.Poll(name, state);
	assert(!state.HadCompilation());
	append("ing=42 | defines=8\n");
	log.Poll(name, state);
	assert(state.HadCompilation() && state.Update(50, true, true, 2));
	append("Saved disk cache info (plugin version: 2-0-3-0)\n");
	log.Poll(name, state);
	assert(!state.Update(300, true, true, 250) && state.Elapsed(300) == 50);
	// EOF is not a failure: a later write must be seen by the same reader.
	assert(!state.Update(301, false, false, 0));
	log.Close();
	CloseHandle(writer);
	assert(DeleteFileW(name));
}

int main()
{
	TestLiveLog();
	// Тёплый запуск: обычная инициализация CS и сохранение cache info не считаются компиляцией.
	ShaderStartup warm;
	assert(!warm.Update(33, true, true, 5));
	warm.Observe("Saved disk cache info (plugin version: 2-0-3-0)");
	assert(!warm.Update(36, true, true, 8));
	assert(!warm.HadCompilation() && warm.Elapsed(38) == 38 && warm.CoverStage(false, false) == NativeStage::Inactive);

	// Реальный холодный запуск: компиляция идёт параллельно, затем блокирует kDataLoaded.
	ShaderStartup cold;
	cold.Observe("Disk cache outdated: plugin version changed");
	cold.Observe("[ShaderTiming] Very slow 18850ms | queue_wait=256ms | remaining=3163 | defines=8");
	assert(!cold.Update(25, false, false, 0));
	assert(cold.Elapsed(25) == 25 && cold.CoverStage(false, false) == NativeStage::Compiling);
	assert(cold.Update(51, true, true, 0));
	assert(cold.Elapsed(347) == 51 && cold.Waiting() && cold.CoverStage(false, false) == NativeStage::Waiting);
	cold.Observe("Saved disk cache info (plugin version: 2-0-3-0)");
	assert(!cold.Update(323, true, true, 272));
	assert(cold.Elapsed(323) == 51 && cold.HadCompilation());
	assert(cold.CoverStage(false, false) == NativeStage::Inactive);
	cold.Observe("[Unified Water] Load order or plugin version changed, regenerating flowmap and caches");
	assert(cold.CoverStage(false, false) == NativeStage::Water);
	cold.Observe("[Unified Water] [Cache] Starting async disk cache build for 42 WorldSpaces on 8 threads");
	cold.Observe("[ShaderTiming] Very slow 9229ms | queue_wait=299944ms | remaining=0 | defines=6");
	assert(!cold.Update(331, true, true, 280) && cold.Elapsed(331) == 59);
	assert(cold.CoverStage(false, false) == NativeStage::Water);
	cold.Observe("[Unified Water] [Cache] Disk caches generated in 26529 ms  (42 / 42 complete - 0 failed)");
	assert(cold.CoverStage(false, false) == NativeStage::Inactive);
	assert(!cold.Update(360, false, false, 0));
	assert(cold.CoverStage(true, false) == NativeStage::Inactive);
	assert(cold.Elapsed(361) == 89 && cold.CoverStage(true, true) == NativeStage::Inactive);

	// Инвалидация без slow-task строки: не путаем параллельную работу и короткий cache hit с блокирующей компиляцией.
	ShaderStartup early;
	early.Observe("Deleted disk cache (kept the persistent shader store)");
	assert(!early.Update(20, false, true, 3));
	assert(!early.Update(50, true, true, 1));
	assert(early.Update(52, true, true, 3));
	assert(early.Elapsed(100) == 52);
	// Пользователь пропустил ожидание (ESC) либо CS завершил обработчик без disk cache.
	assert(!early.Update(101, true, false, 0));
	assert(early.Elapsed(110) == 61);
	assert(!early.Update(111, false, true, 10));

	// Неверные строки не создают ложную компиляцию; один завершённый шейдер не задерживает таймер.
	ShaderStartup zero;
	zero.Observe("[ShaderTiming] remaining=broken");
	assert(!zero.HadCompilation());
	zero.Observe("[ShaderTiming] Very slow 8300ms | remaining=0 | defines=8");
	assert(zero.HadCompilation() && !zero.Update(20, true, true, 5));
	assert(zero.Elapsed(30) == 30 && zero.CoverStage(true, false) == NativeStage::Inactive);

	const auto standard = Startup::NativeShaderArea(1920, 1080);
	const auto wide = Startup::NativeShaderArea(3440, 1440);
	const auto uhd = Startup::NativeShaderArea(3840, 2160);
	assert(standard.width == 720 && standard.height == 300);
	assert(wide.width == 960 && wide.height == 400);
	assert(uhd.width == 1440 && uhd.height == 600);
}
