#include "shader_log.h"

namespace Startup
{
	void ShaderLog::Close()
	{
		if (file != INVALID_HANDLE_VALUE) {
			CloseHandle(file);
			file = INVALID_HANDLE_VALUE;
		}
		partial.clear();
	}

	void ShaderLog::Poll(const std::filesystem::path& path, ShaderStartup& state)
	{
		if (path.empty()) return;
		if (file == INVALID_HANDLE_VALUE) {
			file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE) return;
			// Не использовать журнал прошлого запуска, например если CS не дошёл до инициализации.
			FILETIME created{}, exit{}, kernel{}, user{}, written{};
			if (GetProcessTimes(GetCurrentProcess(), &created, &exit, &kernel, &user) &&
				GetFileTime(file, nullptr, nullptr, &written) && CompareFileTime(&written, &created) < 0) {
				Close();
				return;
			}
		}
		// Ограничиваем работу за один тик даже при включенном debug-логе CS.
		char bytes[16384];
		for (int chunk = 0; chunk < 16; ++chunk) {
			DWORD read{};
			if (!ReadFile(file, bytes, sizeof(bytes), &read, nullptr)) {
				Close();
				return;
			}
			if (!read) return;
			partial.append(bytes, read);
			std::size_t start = 0;
			for (auto end = partial.find('\n', start); end != std::string::npos; end = partial.find('\n', start)) {
				state.Observe(std::string_view(partial).substr(start, end - start));
				start = end + 1;
			}
			if (start) partial.erase(0, start);
			if (partial.size() > 65536) partial.clear();
		}
	}
}
