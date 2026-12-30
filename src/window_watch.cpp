#include "window_watch.hpp"

#include <cwctype>
#include <iterator>
#include <utility>

namespace {

std::wstring GetProcessImagePath(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return {};
    }

    wchar_t buffer[32768];
    DWORD length = static_cast<DWORD>(std::size(buffer));
    std::wstring path;
    if (QueryFullProcessImageNameW(process, 0, buffer, &length)) {
        path.assign(buffer, length);
    }
    CloseHandle(process);
    return path;
}

std::wstring BaseNameOf(std::wstring path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

struct EnumContext {
    const std::wstring* needle = nullptr;
    DWORD ownPid = 0;
    std::vector<WindowCandidate> windows;
};

BOOL CALLBACK EnumCandidateWindows(HWND hwnd, LPARAM lparam) {
    auto& ctx = *reinterpret_cast<EnumContext*>(lparam);

    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == ctx.ownPid) {
        return TRUE;
    }

    RECT client{};
    if (!GetClientRect(hwnd, &client)) {
        return TRUE;
    }
    const int clientWidth = client.right - client.left;
    const int clientHeight = client.bottom - client.top;

    std::wstring path = GetProcessImagePath(pid);
    std::wstring name = path.empty() ? std::wstring{} : BaseNameOf(std::move(path));
    const bool nameKnown = !name.empty();
    if (!ctx.needle->empty() && nameKnown &&
        ToLowerInvariant(name).find(*ctx.needle) == std::wstring::npos) {
        return TRUE;
    }

    if (nameKnown) {
        // A Roblox process may host the prompt in its own small owned popup, possibly untitled,
        // so only tiny helper windows are skipped here; the pixel scan rejects the rest.
        if (clientWidth < 120 || clientHeight < 120) {
            return TRUE;
        }
    } else {
        // Process name unavailable (for example an elevated target): require the familiar
        // large titled window shape before spending a screen capture on it.
        if (clientWidth < 400 || clientHeight < 300) {
            return TRUE;
        }
        wchar_t titleBuffer[64];
        if (GetWindowTextW(hwnd, titleBuffer, static_cast<int>(std::size(titleBuffer))) <= 0) {
            return TRUE;
        }
    }

    WindowCandidate candidate;
    candidate.hwnd = hwnd;
    candidate.pid = pid;
    candidate.processName = std::move(name);
    ctx.windows.push_back(std::move(candidate));
    return TRUE;
}

} // namespace

std::wstring ToLowerInvariant(std::wstring text) {
    for (wchar_t& ch : text) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return text;
}

std::vector<WindowCandidate> ListCandidateWindows(const std::wstring& processNameNeedle) {
    const std::wstring needle = ToLowerInvariant(processNameNeedle);
    EnumContext ctx;
    ctx.needle = &needle;
    ctx.ownPid = GetCurrentProcessId();
    EnumWindows(EnumCandidateWindows, reinterpret_cast<LPARAM>(&ctx));
    return ctx.windows;
}

bool IsWindowStillUsable(HWND hwnd) {
    return hwnd != nullptr && IsWindow(hwnd) && IsWindowVisible(hwnd) && !IsIconic(hwnd);
}

bool IsForegroundRelatedTo(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }
    const HWND foreground = GetForegroundWindow();
    if (!foreground) {
        return false;
    }
    if (foreground == hwnd) {
        return true;
    }
    if (GetAncestor(foreground, GA_ROOT) == GetAncestor(hwnd, GA_ROOT)) {
        return true;
    }
    DWORD foregroundPid = 0;
    DWORD windowPid = 0;
    GetWindowThreadProcessId(foreground, &foregroundPid);
    GetWindowThreadProcessId(hwnd, &windowPid);
    return foregroundPid != 0 && foregroundPid == windowPid;
}

bool EnsureWindowForeground(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }
    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    if (GetForegroundWindow() == hwnd) {
        return true;
    }

    const HWND foreground = GetForegroundWindow();
    const DWORD foregroundThread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD targetThread = GetWindowThreadProcessId(hwnd, nullptr);
    const DWORD selfThread = GetCurrentThreadId();

    bool attachedForeground = false;
    bool attachedTarget = false;
    if (foregroundThread != 0 && foregroundThread != selfThread) {
        attachedForeground = AttachThreadInput(selfThread, foregroundThread, TRUE) != FALSE;
    }
    if (targetThread != 0 && targetThread != selfThread && targetThread != foregroundThread) {
        attachedTarget = AttachThreadInput(selfThread, targetThread, TRUE) != FALSE;
    }

    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (GetForegroundWindow() != hwnd) {
        // Foreground lock workaround: a synthetic Alt tap lets the shell allow the switch.
        INPUT alt[2]{};
        alt[0].type = INPUT_KEYBOARD;
        alt[0].ki.wVk = VK_MENU;
        alt[1].type = INPUT_KEYBOARD;
        alt[1].ki.wVk = VK_MENU;
        alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, alt, sizeof(INPUT));
        SetForegroundWindow(hwnd);
    }

    if (attachedTarget) {
        AttachThreadInput(selfThread, targetThread, FALSE);
    }
    if (attachedForeground) {
        AttachThreadInput(selfThread, foregroundThread, FALSE);
    }

    return GetForegroundWindow() == hwnd;
}
