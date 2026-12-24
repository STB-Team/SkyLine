#include "startup_exit.h"
#include <cassert>

int main()
{
	Startup::MenuWait wait;
	assert(!wait.Expired(150, 25, false));
	assert(!wait.Expired(151, 25, true));
	assert(!wait.Expired(160.99, 25, true));
	assert(wait.Expired(161, 25, true));
	Startup::MenuWait late;
	assert(!late.Expired(204, 25, true));
	assert(late.Expired(205, 25, true));
	Startup::MenuWait absent;
	assert(absent.Expired(205, 25, false));

	const auto create = [](const wchar_t* name) {
		return CreateWindowExW(0, name, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
	};
	const HWND dialog = create(L"#32770");
	const HWND ordinary = create(L"STATIC");
	assert(dialog && ordinary);
	assert(Startup::ProcessDialog(dialog));
	assert(!Startup::ProcessDialog(ordinary));
	assert(!Startup::ProcessDialog(nullptr));
	DestroyWindow(dialog);
	DestroyWindow(ordinary);
}
