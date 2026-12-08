#pragma once

#include <Windows.h>
#include <memory>

namespace Startup
{
	// Захватываем только окно игры, пока заставка скрывает нативные индикаторы CS.
	// Вне Startup не создаём графических ресурсов и не сохраняем кадры на диск.
	class ShaderCapture
	{
	public:
		enum class Result { NoFrame, Unchanged, Updated, Failed };
		ShaderCapture();
		~ShaderCapture();
		ShaderCapture(const ShaderCapture&) = delete;
		ShaderCapture& operator=(const ShaderCapture&) = delete;
		bool Start(HWND game);
		void Stop();
		Result Poll(SIZE client);
		void Draw(HDC dc) const;
		RECT Bounds() const;
		bool Visible() const;
		// Владение возвращённым HRGN передаётся вызывающему коду.
		HRGN CopyLastCardRegion() const;
		void ForgetCardRegion();
	private:
		struct Impl;
		std::unique_ptr<Impl> impl;
	};
}
