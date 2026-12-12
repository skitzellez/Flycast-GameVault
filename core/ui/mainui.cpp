/*
	Copyright 2020 flyinghead

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "mainui.h"
#include "hw/pvr/Renderer_if.h"
#include "gui.h"
#include "oslib/oslib.h"
#include "wsi/context.h"
#include "cfg/option.h"
#include "emulator.h"
#include "imgui_driver.h"
#include "profiler/fc_profiler.h"
#include "oslib/i18n.h"

#include <chrono>
#include <thread>
#ifdef TARGET_UWP
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.Storage.h>
#include <windows.h>
void dc_exit();
// Game Vault 12-07 (bizzle6791 10-28: one combo back to Game Vault in every emulator): Menu + LB + RB held for 2 s,
// without View, does what Exit does when Game Vault started the game. Test hook: gv_leave.txt in LocalState.

// Game Vault test hook (12-09): gv_press.txt in LocalState presses player 1's Dreamcast buttons, so online menus can be
// tested on a console with no controller in reach. Steps split by '-': a button (a b x y start up down left right,
// or savestate),
// "button=ms" holds it that long (default 150), a plain number waits that many ms. The file is read once and deleted.
#include "input/gamepad.h"
#include "input/gamepad_device.h"
#include <vector>
struct GvPressStep { u32 mask; int ms; };
static std::vector<GvPressStep> gvPressSteps;
static size_t gvPressAt;
static bool gvPressDown;
static int gvPressPhase;
static std::chrono::steady_clock::time_point gvPressSince;
static void gvReadPresses()
{
	std::string all;
	try {
		const std::wstring f = std::wstring(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path()) + L"\\gv_press.txt";
		const HANDLE h = CreateFile2(f.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
		if (h == INVALID_HANDLE_VALUE)
			return;
		char buf[1024];
		DWORD got = 0;
		if (ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr))
			all.assign(buf, got);
		CloseHandle(h);
		DeleteFileW(f.c_str());
	} catch (...) {
		return;
	}
	INFO_LOG(BOOT, "Game Vault: test presses: %s", all.c_str());
	gvPressSteps.clear();
	gvPressAt = 0;
	gvPressDown = false;
	gvPressPhase = 0;
	size_t pos = 0;
	while (pos <= all.size())
	{
		size_t end = all.find('-', pos);
		if (end == std::string::npos)
			end = all.size();
		std::string step = all.substr(pos, end - pos);
		pos = end + 1;
		while (!step.empty() && (step.back() == '\r' || step.back() == '\n' || step.back() == ' '))
			step.pop_back();
		if (step.empty())
			continue;
		int ms = 150;
		const size_t eq = step.find('=');
		if (eq != std::string::npos)
		{
			ms = atoi(step.c_str() + eq + 1);
			step.resize(eq);
		}
		u32 m = 0;
		if (step == "a") m = DC_BTN_A;
		else if (step == "b") m = DC_BTN_B;
		else if (step == "x") m = DC_BTN_X;
		else if (step == "y") m = DC_BTN_Y;
		else if (step == "start") m = DC_BTN_START;
		else if (step == "up") m = DC_DPAD_UP;
		else if (step == "down") m = DC_DPAD_DOWN;
		else if (step == "left") m = DC_DPAD_LEFT;
		else if (step == "right") m = DC_DPAD_RIGHT;
		else if (step == "savestate") m = 0xFFFFFFFFu;   // 12-12: saves a state, as the menu's Save State does
		else if (step[0] >= '0' && step[0] <= '9') ms = atoi(step.c_str());
		else continue;
		gvPressSteps.push_back({m, ms});
	}
	gvPressSince = std::chrono::steady_clock::now();
}
// each frame, after the controllers were read: phase 0 press, 1 holding, 2 the gap after it (150 ms)
static void gvApplyPresses()
{
	if (gvPressAt >= gvPressSteps.size())
		return;
	const auto now = std::chrono::steady_clock::now();
	const GvPressStep& st = gvPressSteps[gvPressAt];
	const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - gvPressSince).count();
	if (st.mask == 0xFFFFFFFFu)
	{
		gvPressAt++;
		gvPressSince = now;
		INFO_LOG(BOOT, "Game Vault: test presses: save state");
		gui_saveState();
		return;
	}
	if (st.mask == 0)   // a wait
	{
		if (since >= st.ms)
		{
			gvPressAt++;
			gvPressSince = now;
		}
		return;
	}
	if (!gvPressDown)
	{
		if (since >= 0 && gvPressPhase == 0)
		{
			kcode[0] &= ~st.mask;
			gvPressDown = true;
			gvPressSince = now;
		}
		else if (gvPressPhase == 2 && since >= 150)
		{
			gvPressPhase = 0;
			gvPressAt++;
			gvPressSince = now;
		}
		return;
	}
	if (since < st.ms)
	{
		kcode[0] &= ~st.mask;   // a real pad's event may have set it back
		return;
	}
	kcode[0] |= st.mask;
	gvPressDown = false;
	gvPressPhase = 2;
	gvPressSince = now;
}

static bool gvPollLeave()
{
	extern std::string launchOnExitUri;
	using clock = std::chrono::steady_clock;
	static clock::time_point since{}, poll{}, filePoll{};
	if (launchOnExitUri.empty())
		return false;
	const auto now = clock::now();
	if (now - poll < std::chrono::milliseconds(100))
		return false;
	poll = now;
	bool held = false;
	try {
		using winrt::Windows::Gaming::Input::GamepadButtons;
		const auto want = GamepadButtons::Menu | GamepadButtons::LeftShoulder | GamepadButtons::RightShoulder;
		for (const auto& pad : winrt::Windows::Gaming::Input::Gamepad::Gamepads())
		{
			const auto b = pad.GetCurrentReading().Buttons;
			held |= (b & want) == want && (b & GamepadButtons::View) != GamepadButtons::View;
		}
	} catch (...) { }
	bool leave = false;
	if (!held)
		since = {};
	else if (since == clock::time_point{})
		since = now;
	else if (now - since >= std::chrono::seconds(2))
		leave = true;
	if (now - filePoll >= std::chrono::seconds(1))
	{
		filePoll = now;
		try {
			const std::wstring f = std::wstring(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path()) + L"\\gv_leave.txt";
			if (DeleteFileW(f.c_str()))
				leave = true;
		} catch (...) { }
		gvReadPresses();
	}
	if (leave)
		INFO_LOG(BOOT, "Game Vault: Menu + LB + RB held, back to Game Vault");
	return leave;
}
#endif

static bool mainui_enabled;
u32 MainFrameCount;
static bool forceReinit;

bool mainui_rend_frame()
{
	FC_PROFILE_SCOPE;

	os_DoEvents();
	os_UpdateInputState();
#ifdef TARGET_UWP
	gvApplyPresses();
#endif

	if (gui_is_open())
	{
		try {
			gui_display_ui();
		} catch (const FlycastException& e) {
			// Assume this is a graphics API issue
			forceReinit = true;
			return false;
		}
#ifndef TARGET_IPHONE
		std::this_thread::sleep_for(std::chrono::milliseconds(16));
#endif
	}
	else
	{
		try {
			if (!emu.render())
				return false;
			if (config::ProfilerEnabled && config::ProfilerDrawToGUI)
				gui_display_profiler();
		} catch (const RendererException& e) {
			gui_error(i18n::Ts("Renderer error:") + "\n" + e.what() + "\n\n"
					+ i18n::Ts("The game has been paused but it is recommended to restart Flycast"));
			rend_term_renderer();
			if (!rend_init_renderer())
				ERROR_LOG(RENDERER, "Renderer re-initialization failed");
			gui_open_settings();
			return false;
		} catch (const FlycastException& e) {
			gui_stop_game(e.what());
			return false;
		}
	}
	MainFrameCount++;

	return true;
}

void mainui_init()
{
	if (!rend_init_renderer()) {
		ERROR_LOG(RENDERER, "Renderer initialization failed");
		gui_error(i18n::T("Renderer initialization failed.\nPlease select a different graphics API"));
	}
}

void mainui_term()
{
	rend_term_renderer();
}

void mainui_loop(bool forceStart)
{
	ThreadName _("Flycast-rend");
	if (forceStart)
		mainui_enabled = true;
	mainui_init();
	RenderType currentRenderer = config::RendererType;

	while (mainui_enabled)
	{
		fc_profiler::startThread("main");
#ifdef TARGET_UWP
		if (gvPollLeave())
		{
			dc_exit();
			break;
		}
#endif

		if (mainui_rend_frame() && imguiDriver != nullptr)
		{
			try {
				imguiDriver->present();
			} catch (const FlycastException& e) {
				forceReinit = true;
			}
		}
		if (imguiDriver == nullptr)
			forceReinit = true;

		if (config::RendererType != currentRenderer || forceReinit)
		{
			mainui_term();
			int prevApi = isOpenGL(currentRenderer) ? 0 : isVulkan(currentRenderer) ? 1 : currentRenderer == RenderType::DirectX9 ? 2 : 3;
			int newApi = isOpenGL(config::RendererType) ? 0 : isVulkan(config::RendererType) ? 1 : config::RendererType == RenderType::DirectX9 ? 2 : 3;
			if (newApi != prevApi || forceReinit)
			{
				try {
					switchRenderApi();
				} catch (const FlycastException& e) {
					ERROR_LOG(RENDERER, "switchRenderApi failed: %s", e.what());
					if (prevApi == newApi)
						// fatal
						throw;
					// try to go back to the previous API
					config::RendererType = currentRenderer;
					try {
						switchRenderApi();
					} catch (const FlycastException& e) {
						ERROR_LOG(RENDERER, "Falling back to previous renderer also failed: %s", e.what());
						// fatal
						throw;
					}
				}
			}
			mainui_init();
			forceReinit = false;
			currentRenderer = config::RendererType;
		}

		fc_profiler::endThread(config::ProfilerFrameWarningTime);
	}

	mainui_term();
}

void mainui_start()
{
	mainui_enabled = true;
}

void mainui_stop()
{
	mainui_enabled = false;
}

void mainui_reinit()
{
	forceReinit = true;
}
