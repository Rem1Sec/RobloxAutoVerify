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
#include <string>
#include <vector>

struct WindowCandidate {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring processName; // empty when the process could not be queried
};

// Lists visible, non-minimized top-level windows in z-order (topmost first).
// A non-empty needle keeps windows whose process exe name contains it; matching windows are
// kept from 120x120 with or without a title so an owned prompt popup is not missed. Windows
// whose process name cannot be queried are kept with the stricter 400x300 + title shape so
// elevated targets still get a visual check.
std::vector<WindowCandidate> ListCandidateWindows(const std::wstring& processNameNeedle);

// True while hwnd is a real, visible, non-minimized window.
bool IsWindowStillUsable(HWND hwnd);

// Tries to bring hwnd to the foreground and reports whether it is actually foreground afterwards.
bool EnsureWindowForeground(HWND hwnd);

// True when the foreground window is hwnd itself, shares its root ancestor, or belongs to the
// same process. Tolerates owned/child popups that legitimately hold the foreground.
bool IsForegroundRelatedTo(HWND hwnd);

std::wstring ToLowerInvariant(std::wstring text);
