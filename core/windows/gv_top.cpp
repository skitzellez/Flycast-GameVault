/*
	Copyright (c) 2026 Skitzelles - part of Game Vault, https://github.com/skitzellez/xbox-game-vault
	GPL-2.0, like Flycast.

	A launcher in the package may start Flycast from this module (FlycastTopMain, beside the SDL WinMain) and pass
	this table. Also: how the last run ended (LocalState\run_state.txt: running, closed, suspended or crashed).
*/
#ifdef TARGET_UWP
#include <windows.h>
#include <SDL.h>
#include <SDL_main.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cwchar>
#include <string>
#include <thread>

struct FlycastBaseApi
{
	uint32_t size, version;
	void (*log)(const wchar_t* line);
	const char* (*av_version_info)();
	const wchar_t* local_folder;
	uint8_t* top_base;
	uint64_t top_size;
	const wchar_t* top_version;
	const wchar_t* top_from;
	void (*mark_good)();
	void (*set_crash_filter)(long (*filter)(void* exception_pointers));
};
static const FlycastBaseApi* g_gvBase = nullptr;

void GvRunState(const char* state)
{
	if (!g_gvBase || !g_gvBase->local_folder)
		return;
	const std::wstring path = std::wstring(g_gvBase->local_folder) + L"\\run_state.txt";
	const HANDLE f = CreateFile2(path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
	if (f == INVALID_HANDLE_VALUE)
		return;
	DWORD written = 0;
	WriteFile(f, state, (DWORD)strlen(state), &written, nullptr);
	FlushFileBuffers(f);
	CloseHandle(f);
}

// "FlycastTop+0x1234" inside the top layer, "ucrtbase.dll+0x5678" inside a loaded DLL, "?" when it is neither
const char* GvWhere(uintptr_t addr, char* buf, size_t size)
{
	if (g_gvBase && g_gvBase->top_base && addr >= (uintptr_t)g_gvBase->top_base && addr < (uintptr_t)g_gvBase->top_base + g_gvBase->top_size)
	{
		snprintf(buf, size, "FlycastTop+0x%llx", (unsigned long long)(addr - (uintptr_t)g_gvBase->top_base));
		return buf;
	}
	HMODULE m = nullptr;
	if (addr > 0x10000 && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &m) && m)
	{
		wchar_t path[MAX_PATH] = {};
		GetModuleFileNameW(m, path, MAX_PATH);
		const wchar_t* name = wcsrchr(path, L'\\');
		snprintf(buf, size, "%ls+0x%llx", name ? name + 1 : path, (unsigned long long)(addr - (uintptr_t)m));
		return buf;
	}
	snprintf(buf, size, "?");
	return buf;
}

// called by the fault handler before the process is ended
LONG WINAPI GvCrashMarker(EXCEPTION_POINTERS*)
{
	GvRunState("crashed");
	return EXCEPTION_CONTINUE_SEARCH;
}

// Windows does not call an unhandled-exception filter in this module when a launcher loaded it, so the launcher's
// own filter calls this one: Flycast's fault handler (memory tricks of the recompiler and crashes) keeps working.
// Returns true when a launcher takes it.
static LONG(WINAPI* g_gvFilter)(EXCEPTION_POINTERS*) = nullptr;
bool GvUseFaultFilter(LONG(WINAPI* filter)(EXCEPTION_POINTERS*))
{
	if (!g_gvBase || g_gvBase->version < 2 || !g_gvBase->set_crash_filter)
		return false;
	g_gvFilter = filter;
	g_gvBase->set_crash_filter([](void* p) -> long {
		return g_gvFilter ? g_gvFilter(static_cast<EXCEPTION_POINTERS*>(p)) : EXCEPTION_CONTINUE_SEARCH;
	});
	return true;
}

extern "C" __declspec(dllexport) int FlycastTopMain(const FlycastBaseApi* api)
{
	g_gvBase = api;
	GvUseFaultFilter(GvCrashMarker);
	GvRunState("running");
	// (not atexit: a module loaded by the launcher never runs its own atexit list)
	if (api->version >= 2 && api->mark_good)
		std::thread([] {
			std::this_thread::sleep_for(std::chrono::seconds(45));
			g_gvBase->mark_good();
		}).detach();
	const int ret = SDL_WinRTRunApp(SDL_main, nullptr);
	GvRunState("closed");
	return ret;
}
#endif
