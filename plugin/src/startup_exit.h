#pragma once

#include <Windows.h>

namespace Startup
{
	inline bool IsDialog(HWND hwnd)
	{
		return GetClassLongPtrW(hwnd, GCW_ATOM) == 32770;  // Системный класс диалогов Windows (#32770).
	}

	inline bool ProcessDialog(HWND hwnd)
	{
		DWORD pid = 0;
		return hwnd && GetWindowThreadProcessId(hwnd, &pid) && pid == GetCurrentProcessId() && IsDialog(hwnd);
	}

	struct MenuWait
	{
		double since = -1;

		bool Expired(double now, double loadedAt, bool menuOpen)
		{
			if (menuOpen && since < 0) since = now;
			return (since >= 0 && now - since >= 10.0) || now - loadedAt >= 180.0;
		}
	};
}
