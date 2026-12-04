#pragma once

#include <Windows.h>
#include <filesystem>
#include <string>
#include "shader_startup.h"

namespace Startup
{
	// Читаем только новые завершённые строки журнала CS, без вмешательства в его компилятор или рендер.
	class ShaderLog
	{
	public:
		ShaderLog() = default;
		ShaderLog(const ShaderLog&) = delete;
		ShaderLog& operator=(const ShaderLog&) = delete;
		~ShaderLog() { Close(); }
		void Close();
		void Poll(const std::filesystem::path& path, ShaderStartup& state);

	private:
		HANDLE file = INVALID_HANDLE_VALUE;
		std::string partial;
	};
}
