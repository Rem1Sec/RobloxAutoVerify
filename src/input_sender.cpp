#include "input_sender.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>

namespace {

std::atomic<bool> g_leftButtonDown{false};
std::atomic<DWORD> g_lastPressError{0};

void SendAbsoluteMove(int x, int y) noexcept {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 1 || vh <= 1) {
        SetCursorPos(x, y);
        return;
    }

    const double normalizedX = static_cast<double>(x - vx) * 65535.0 / static_cast<double>(vw - 1);
    const double normalizedY = static_cast<double>(y - vy) * 65535.0 / static_cast<double>(vh - 1);

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>(std::lround(std::clamp(normalizedX, 0.0, 65535.0)));
    input.mi.dy = static_cast<LONG>(std::lround(std::clamp(normalizedY, 0.0, 65535.0)));
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        SetCursorPos(x, y);
    }
}

} // namespace

void ForceReleaseInjectedLeftButton() noexcept {
    if (g_leftButtonDown.exchange(false)) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &input, sizeof(INPUT));
    }
}

MouseHold::~MouseHold() {
    ForceReleaseInjectedLeftButton();
}

void MouseHold::MoveTo(int screenX, int screenY) noexcept {
    SendAbsoluteMove(screenX, screenY);
}

bool MouseHold::Press(const std::function<bool()>& stillValid) {
    g_lastPressError.store(0);
    if (g_leftButtonDown.load()) {
        return true;
    }
    if (!stillValid()) {
        return false;
    }

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        g_lastPressError.store(GetLastError());
        return false;
    }

    g_leftButtonDown.store(true);
    return true;
}

DWORD LastInputFailureError() noexcept {
    return g_lastPressError.load();
}

void MouseHold::KeepPinnedAt(int screenX, int screenY) {
    if (!g_leftButtonDown.load()) {
        return;
    }
    POINT current{};
    if (!GetCursorPos(&current) || std::abs(current.x - screenX) > 1 || std::abs(current.y - screenY) > 1) {
        SetCursorPos(screenX, screenY);
    }
}

void MouseHold::Release() {
    ForceReleaseInjectedLeftButton();
}
