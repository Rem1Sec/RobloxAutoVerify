#pragma once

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

#include <functional>

// Owns an injected left-button hold. The destructor always releases the button.
class MouseHold {
public:
    MouseHold() = default;
    ~MouseHold();
    MouseHold(const MouseHold&) = delete;
    MouseHold& operator=(const MouseHold&) = delete;

    // Moves the cursor to (screenX, screenY) with an absolute mouse move.
    void MoveTo(int screenX, int screenY) noexcept;

    // Injects a left-button press. stillValid is re-checked right before the press.
    bool Press(const std::function<bool()>& stillValid);

    // Re-centres the cursor while the injected button is held.
    void KeepPinnedAt(int screenX, int screenY);

    // Injects a left-button release if the injected button is still down.
    void Release();
};

// Safe to call from shutdown paths: releases the injected button if it is down.
void ForceReleaseInjectedLeftButton() noexcept;

// Win32 error from the last failed SendInput press, or 0 when the press did not fail in SendInput.
DWORD LastInputFailureError() noexcept;
