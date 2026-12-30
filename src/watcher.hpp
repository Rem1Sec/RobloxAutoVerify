#pragma once

#include "app_state.hpp"

#include <atomic>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

struct WatcherContext {
    std::wstring processNeedle = L"roblox";
    const std::atomic<bool>* stopRequested = nullptr;
    StatusBoard* board = nullptr;
    HWND notifyWindow = nullptr;
};

inline constexpr UINT kStatusMessage = WM_APP + 1;

// Worker-thread entry point: watches for the hold prompt, presses the button, follows the
// blue fill and releases the button one second after the fill reaches 100%.
void RunWatcher(const WatcherContext& context);
