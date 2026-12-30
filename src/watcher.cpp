#include "watcher.hpp"
#include "button_finder.hpp"
#include "input_sender.hpp"
#include "window_watch.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr DWORD kIdlePollMs = 220;
constexpr DWORD kHoldPollMs = 25;
constexpr DWORD kProbeMs = 80;
constexpr DWORD kRetryCooldownMs = 800;
constexpr DWORD kDoneDisplayMs = 1100;
// Long enough for hover styling to settle before the unfilled baseline is captured.
constexpr DWORD kHoverSettleMs = 180;
constexpr DWORD kHoverToPressMs = 40;
constexpr ULONGLONG kMaxHoldMs = 90'000;
constexpr ULONGLONG kReleaseDelayMs = 1000;
constexpr float kFullFillThreshold = 0.97f;
// First probe already shows this much change: the press itself repainted the button, so that
// frame becomes the zero point for fill progress.
constexpr float kPressRebaseFraction = 0.55f;
// A "full" button within this window that jumped straight from mostly unfilled is a delayed
// press-style repaint, not a completed hold, and gets rebased instead of releasing.
constexpr ULONGLONG kPressStyleGuardMs = 1000;
constexpr float kPressStyleJumpFrom = 0.50f;
// Consecutive idle polls that must show the navy unfilled button again before a completed
// prompt is treated as failed and retried in place.
constexpr int kResetConfirmPolls = 3;

constexpr wchar_t kSearchingDetail[] =
    L"Watching for the Security prompt. I'll press the button the moment it appears.";
constexpr wchar_t kHoldingDetail[] =
    L"I'll release the button one second after the fill reaches 100%.";

std::wstring Format(const wchar_t* format, ...) {
    wchar_t buffer[1024];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(buffer, std::size(buffer), _TRUNCATE, format, args);
    va_end(args);
    buffer[std::size(buffer) - 1] = L'\0';
    return buffer;
}

std::wstring HwndText(HWND hwnd) {
    return Format(L"0x%llX", static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(hwnd)));
}

std::wstring ForegroundText(HWND tracked) {
    const HWND foreground = GetForegroundWindow();
    DWORD pid = 0;
    if (foreground) {
        GetWindowThreadProcessId(foreground, &pid);
    }
    return Format(L"fg=%s fgPid=%lu fgRelated=%d", HwndText(foreground).c_str(), pid,
                  foreground && IsForegroundRelatedTo(tracked) ? 1 : 0);
}

// Line log next to the exe (RobloxAutoVerify.log). Appends across runs and starts fresh once
// the file exceeds 4 MiB. Logging never blocks or stops the watcher.
class LogFile {
public:
    LogFile() {
        wchar_t modulePath[32768]{};
        const DWORD length = GetModuleFileNameW(nullptr, modulePath, static_cast<DWORD>(std::size(modulePath)));
        const std::wstring full(modulePath, length);
        const size_t slash = full.find_last_of(L"\\/");
        const std::wstring directory = slash == std::wstring::npos ? std::wstring{} : full.substr(0, slash + 1);
        path_ = directory + L"RobloxAutoVerify.log";

        DWORD disposition = OPEN_ALWAYS;
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExW(path_.c_str(), GetFileExInfoStandard, &attributes)) {
            const unsigned long long size =
                (static_cast<unsigned long long>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
            if (size > kMaxLogBytes) {
                disposition = CREATE_ALWAYS;
            }
        }
        handle_ = CreateFileW(path_.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    ~LogFile() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
    }

    LogFile(const LogFile&) = delete;
    LogFile& operator=(const LogFile&) = delete;

    [[nodiscard]] const std::wstring& Path() const noexcept { return path_; }

    void Write(const std::wstring& line) {
        if (handle_ == INVALID_HANDLE_VALUE) {
            return;
        }
        const unsigned long long elapsed = GetTickCount64() - startTick_;
        char prefix[40];
        const int prefixLength =
            std::snprintf(prefix, sizeof(prefix), "[%llu.%03llu] ", elapsed / 1000, elapsed % 1000);
        std::string payload(prefix, prefixLength > 0 ? static_cast<size_t>(prefixLength) : 0);
        const int needed = WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(line.size()),
                                               nullptr, 0, nullptr, nullptr);
        if (needed > 0) {
            const size_t offset = payload.size();
            payload.resize(offset + static_cast<size_t>(needed));
            WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(line.size()),
                                payload.data() + offset, needed, nullptr, nullptr);
        }
        payload += "\r\n";
        DWORD written = 0;
        WriteFile(handle_, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr);
    }

private:
    static constexpr unsigned long long kMaxLogBytes = 4ull * 1024ull * 1024ull;

    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::wstring path_;
    ULONGLONG startTick_ = GetTickCount64();
};

struct HitInfo {
    HWND hit = nullptr;   // deepest window at the point
    HWND root = nullptr;  // top-level ancestor that receives activation
    DWORD pid = 0;
    std::wstring className;
};

struct PointSearch {
    POINT point{};
    HWND found = nullptr;
};

BOOL CALLBACK FindTopWindowAtPoint(HWND hwnd, LPARAM lparam) {
    auto& search = *reinterpret_cast<PointSearch*>(lparam);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }
    RECT rect{};
    if (!GetWindowRect(hwnd, &rect) || !PtInRect(&rect, search.point)) {
        return TRUE;
    }
    // EnumWindows walks top-level windows topmost first, so the first hit is the top one.
    search.found = hwnd;
    return FALSE;
}

HitInfo HitTestAt(POINT screenPoint) {
    HitInfo info;
    info.hit = WindowFromPoint(screenPoint);
    if (!info.hit) {
        // WindowFromPoint comes back empty for protected targets (for example an elevated
        // process under UIPI) even though the pixels are on screen. Fall back to our own
        // z-order walk over visible top-level windows covering the point.
        PointSearch search;
        search.point = screenPoint;
        EnumWindows(FindTopWindowAtPoint, reinterpret_cast<LPARAM>(&search));
        info.hit = search.found;
    }
    if (!info.hit) {
        return info;
    }
    info.root = GetAncestor(info.hit, GA_ROOT);
    if (!info.root) {
        info.root = info.hit;
    }
    GetWindowThreadProcessId(info.root, &info.pid);
    wchar_t className[128]{};
    GetClassNameW(info.root, className, static_cast<int>(std::size(className)));
    info.className = className;
    return info;
}

void PublishStatus(const WatcherContext& context, AppPhase phase, const wchar_t* headline,
                   const wchar_t* detail, float fill) {
    if (!context.board) {
        return;
    }
    AppStatus status;
    status.phase = phase;
    status.headline = headline;
    status.detail = detail;
    status.fill = fill;
    if (context.board->Set(std::move(status)) && context.notifyWindow) {
        PostMessageW(context.notifyWindow, kStatusMessage, 0, 0);
    }
}

void PublishSearching(const WatcherContext& context) {
    PublishStatus(context, AppPhase::Searching, L"Waiting for verification", kSearchingDetail, 0.0f);
}

struct ScanMatch {
    WindowCandidate window;
    ButtonRect button;
    ButtonVisualState buttonState = ButtonVisualState::Absent;
    int clientWidth = 0;
    int clientHeight = 0;
};

std::optional<ScanMatch> FindPromptWindow(const std::vector<WindowCandidate>& windows) {
    for (const WindowCandidate& window : windows) {
        if (!IsWindowStillUsable(window.hwnd)) {
            continue;
        }
        std::vector<PixelBgra> pixels;
        int clientWidth = 0;
        int clientHeight = 0;
        if (!CaptureClientArea(window.hwnd, pixels, clientWidth, clientHeight)) {
            continue;
        }
        const std::optional<ButtonRect> button = FindHoldButton(pixels.data(), clientWidth, clientHeight);
        if (!button) {
            continue;
        }
        ScanMatch match;
        match.window = window;
        match.button = *button;
        match.buttonState = ClassifyButtonState(pixels.data(), clientWidth, clientHeight, *button);
        match.clientWidth = clientWidth;
        match.clientHeight = clientHeight;
        return match;
    }
    return std::nullopt;
}

// Follows fill progress as "fraction of the button background that changed since the zero
// point". The zero point is normally the unfilled frame captured after hover; if the press
// itself repaints the button (press styling), the first probe after pressing becomes the zero
// point instead, so press styling alone can never read as a full bar.
class FillTracker {
public:
    void Begin(const std::vector<PixelBgra>& unfilledPixels) {
        baseline_ = unfilledPixels;
        reference_ = unfilledPixels;
        usingBaseline_ = true;
        firstProbe_ = true;
        lastFill_ = 0.0f;
    }

    float Observe(const std::vector<PixelBgra>& frame, int width, int height, const ButtonRect& button,
                  ULONGLONG elapsedSincePressMs, std::wstring* note) {
        const float vsBaseline = MeasureButtonChange(baseline_.data(), frame.data(), width, height, button);
        if (firstProbe_) {
            firstProbe_ = false;
            if (vsBaseline >= kPressRebaseFraction) {
                reference_ = frame;
                usingBaseline_ = false;
                lastFill_ = 0.0f;
                if (note) {
                    *note = Format(L"rebased-to-pressed (first probe changed %.2f vs unfilled)", vsBaseline);
                }
                return 0.0f;
            }
            lastFill_ = vsBaseline;
            return vsBaseline;
        }

        const float fill = usingBaseline_
                               ? vsBaseline
                               : MeasureButtonChange(reference_.data(), frame.data(), width, height, button);
        if (usingBaseline_ && fill >= kFullFillThreshold && lastFill_ < kPressStyleJumpFrom &&
            elapsedSincePressMs <= kPressStyleGuardMs) {
            const float previous = lastFill_;
            reference_ = frame;
            usingBaseline_ = false;
            lastFill_ = 0.0f;
            if (note) {
                *note = Format(L"rebased-to-pressed (jump %.2f -> %.2f at %llums)", previous, fill,
                               elapsedSincePressMs);
            }
            return 0.0f;
        }

        lastFill_ = fill;
        return fill;
    }

    [[nodiscard]] bool UsingBaseline() const noexcept { return usingBaseline_; }

private:
    std::vector<PixelBgra> baseline_;
    std::vector<PixelBgra> reference_;
    bool usingBaseline_ = true;
    bool firstProbe_ = true;
    float lastFill_ = 0.0f;
};

} // namespace

void RunWatcher(const WatcherContext& context) {
    if (!context.stopRequested || !context.board) {
        return;
    }
    const auto stopped = [&context]() { return context.stopRequested->load(); };
    const DWORD ownPid = GetCurrentProcessId();
    LogFile log;
    log.Write(Format(L"watcher start pid=%lu log=%s", ownPid, log.Path().c_str()));

    HWND lastLoggedMatch = nullptr;
    // One fill per prompt: after a completed hold, ignore the still-visible filled button while
    // verification finishes. Re-arm only after the prompt closes or its button visibly resets
    // to the navy unfilled state (verification failed, retry).
    bool awaitingFreshPrompt = false;
    int resetConfirmPolls = 0;

    while (!stopped()) {
        const std::vector<WindowCandidate> windows = ListCandidateWindows(context.processNeedle);
        const std::optional<ScanMatch> match = FindPromptWindow(windows);
        if (!match) {
            lastLoggedMatch = nullptr;
            if (awaitingFreshPrompt) {
                awaitingFreshPrompt = false;
                resetConfirmPolls = 0;
                log.Write(L"prompt closed after completed hold; watching for a new one");
                PublishSearching(context);
            }
            Sleep(kIdlePollMs);
            continue;
        }
        if (stopped()) {
            break;
        }

        if (awaitingFreshPrompt) {
            const HWND hwnd = match->window.hwnd;
            if (match->buttonState == ButtonVisualState::Unfilled) {
                if (++resetConfirmPolls < kResetConfirmPolls) {
                    Sleep(kIdlePollMs);
                    continue;
                }
                awaitingFreshPrompt = false;
                resetConfirmPolls = 0;
                lastLoggedMatch = nullptr;
                log.Write(Format(L"prompt button reset to unfilled for %d polls; retrying hwnd=%s",
                                 kResetConfirmPolls, HwndText(hwnd).c_str()));
            } else {
                resetConfirmPolls = 0;
                Sleep(kIdlePollMs);
                continue;
            }
        } else if (match->buttonState != ButtonVisualState::Unfilled) {
            awaitingFreshPrompt = true;
            resetConfirmPolls = 0;
            log.Write(Format(L"prompt button is not unfilled (state=%d); waiting for it to close or reset hwnd=%s",
                             static_cast<int>(match->buttonState), HwndText(match->window.hwnd).c_str()));
            PublishStatus(context, AppPhase::Done, L"Verification complete",
                          L"Waiting for the prompt to close…", 1.0f);
            Sleep(kIdlePollMs);
            continue;
        }

        const WindowCandidate& window = match->window;
        const ButtonRect button = match->button;
        if (window.hwnd != lastLoggedMatch) {
            lastLoggedMatch = window.hwnd;
            log.Write(Format(L"prompt found hwnd=%s pid=%lu exe=%s client=%dx%d button=(%d,%d)-(%d,%d)",
                             HwndText(window.hwnd).c_str(), window.pid,
                             window.processName.empty() ? L"?" : window.processName.c_str(),
                             match->clientWidth, match->clientHeight,
                             button.left, button.top, button.right, button.bottom));
        }

        // Only pull the prompt forward when some unrelated app owns the foreground. If any
        // Roblox window is already foreground (main window, owned popup or overlay), leave
        // focus alone: stealing it back is what turns a hold into a click loop.
        if (!IsForegroundRelatedTo(window.hwnd)) {
            const bool raised = EnsureWindowForeground(window.hwnd);
            log.Write(Format(L"raise hwnd=%s ok=%d %s", HwndText(window.hwnd).c_str(), raised ? 1 : 0,
                             ForegroundText(window.hwnd).c_str()));
            Sleep(80);
        }
        if (stopped()) {
            break;
        }
        if (!IsWindowStillUsable(window.hwnd) || !IsForegroundRelatedTo(window.hwnd)) {
            log.Write(Format(L"skip: foreground not related to %s (%s)", HwndText(window.hwnd).c_str(),
                             ForegroundText(window.hwnd).c_str()));
            Sleep(250);
            continue;
        }

        const POINT relativeButton{(button.left + button.right) / 2, (button.top + button.bottom) / 2};

        // ClientToScreen converts a client-relative point to screen space, so the input point
        // must be (0, 0) on every call; reusing the previous output adds the window origin again.
        const auto resolveTarget = [&](POINT& target) -> bool {
            if (!IsWindowStillUsable(window.hwnd)) {
                return false;
            }
            RECT client{};
            POINT origin{0, 0};
            if (!GetClientRect(window.hwnd, &client) || !ClientToScreen(window.hwnd, &origin)) {
                return false;
            }
            const int width = client.right - client.left;
            const int height = client.bottom - client.top;
            if (width != match->clientWidth || height != match->clientHeight) {
                return false; // geometry changed since the button was located
            }
            const RECT clientOnScreen{origin.x, origin.y, origin.x + width, origin.y + height};
            target = POINT{origin.x + relativeButton.x, origin.y + relativeButton.y};
            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (!PtInRect(&clientOnScreen, target) || vw <= 0 || vh <= 0 ||
                target.x < vx || target.y < vy || target.x >= vx + vw || target.y >= vy + vh) {
                return false; // would land off screen or outside the captured client area
            }
            return true;
        };

        POINT target{};
        if (!resolveTarget(target)) {
            log.Write(Format(L"skip: button target unresolved hwnd=%s", HwndText(window.hwnd).c_str()));
            Sleep(200);
            continue;
        }

        POINT savedCursor{};
        GetCursorPos(&savedCursor);

        MouseHold hold;
        // Hover first so hover styling settles and is part of the unfilled baseline capture.
        hold.MoveTo(target.x, target.y);
        Sleep(kHoverSettleMs);
        if (stopped()) {
            break;
        }
        if (!IsWindowStillUsable(window.hwnd) || !IsForegroundRelatedTo(window.hwnd)) {
            log.Write(Format(L"skip: window or focus lost while hovering (%s)",
                             ForegroundText(window.hwnd).c_str()));
            Sleep(150);
            continue;
        }

        std::vector<PixelBgra> baselinePixels;
        int baselineWidth = 0;
        int baselineHeight = 0;
        if (!CaptureClientArea(window.hwnd, baselinePixels, baselineWidth, baselineHeight) ||
            baselineWidth != match->clientWidth || baselineHeight != match->clientHeight ||
            ClassifyButtonState(baselinePixels.data(), baselineWidth, baselineHeight, button) !=
                ButtonVisualState::Unfilled ||
            !IsPromptPanelStillVisible(baselinePixels.data(), baselineWidth, baselineHeight, button)) {
            log.Write(Format(L"skip: baseline capture, unfilled state or panel check failed dims=%dx%d expected=%dx%d",
                             baselineWidth, baselineHeight, match->clientWidth, match->clientHeight));
            Sleep(150);
            continue;
        }

        if (!resolveTarget(target)) {
            log.Write(Format(L"skip: button target unresolved after hover hwnd=%s", HwndText(window.hwnd).c_str()));
            Sleep(200);
            continue;
        }
        hold.MoveTo(target.x, target.y);
        Sleep(kHoverToPressMs);

        // The click lands on whatever window is topmost at the screen point, which may be an
        // owned popup drawn over the captured window. That window must keep the foreground for
        // the whole hold; the captured window alone is not enough. When no window can be
        // resolved at the point (protected target), the captured window is the anchor: the
        // button pixels were just seen on screen at this very spot, so the click is still valid.
        const HitInfo hit = HitTestAt(target);
        if (hit.root && hit.pid == ownPid) {
            log.Write(Format(L"skip: click point (%ld,%ld) is covered by our own window %s", target.x, target.y,
                             HwndText(hit.root).c_str()));
            Sleep(200);
            continue;
        }
        if (hit.root && hit.pid != window.pid) {
            log.Write(Format(L"skip: click point (%ld,%ld) is covered by another window %s pid=%lu class=%s",
                             target.x, target.y, HwndText(hit.root).c_str(), hit.pid, hit.className.c_str()));
            Sleep(200);
            continue;
        }
        const HWND focusAnchor = hit.root ? hit.root : window.hwnd;
        const auto foregroundOkay = [&]() {
            return IsForegroundRelatedTo(window.hwnd) ||
                   (focusAnchor != window.hwnd && IsForegroundRelatedTo(focusAnchor));
        };
        const auto stillValid = [&]() {
            return IsWindowStillUsable(window.hwnd) && foregroundOkay();
        };

        log.Write(Format(L"press target=(%ld,%ld) tracked=%s hit=%s hitRoot=%s hitPid=%lu class=%s anchor=%s %s",
                         target.x, target.y, HwndText(window.hwnd).c_str(), HwndText(hit.hit).c_str(),
                         HwndText(hit.root).c_str(), hit.pid, hit.className.c_str(),
                         HwndText(focusAnchor).c_str(), ForegroundText(window.hwnd).c_str()));

        PublishStatus(context, AppPhase::Detected, L"Verification found",
                      L"Pressing and holding the button…", 0.0f);
        if (!stillValid()) {
            log.Write(Format(L"press skipped: window or focus changed right before pressing (%s)",
                             ForegroundText(window.hwnd).c_str()));
            PublishSearching(context);
            Sleep(300);
            continue;
        }
        if (!hold.Press(stillValid)) {
            const DWORD error = LastInputFailureError();
            if (error != 0) {
                log.Write(Format(L"press failed: SendInput error=%lu", error));
                wchar_t detail[192];
                _snwprintf_s(detail, std::size(detail), _TRUNCATE,
                             L"Windows blocked the click (error %lu). Try running as administrator.", error);
                PublishStatus(context, AppPhase::Searching, L"Waiting for verification", detail, 0.0f);
                Sleep(1000);
            } else {
                log.Write(Format(L"press skipped: window or focus changed while pressing (%s)",
                                 ForegroundText(window.hwnd).c_str()));
                PublishSearching(context);
                Sleep(300);
            }
            continue;
        }

        PublishStatus(context, AppPhase::Holding, L"Holding the button", kHoldingDetail, 0.0f);

        const ULONGLONG holdStart = GetTickCount64();
        FillTracker tracker;
        tracker.Begin(baselinePixels);

        enum class HoldEnd { None, WindowClosed, PromptGone, FocusLost, TimedOut, Filled };
        HoldEnd reason = HoldEnd::None;
        ULONGLONG fullSince = 0;
        int lastPercent = 0;
        int missingPanelChecks = 0;
        int captureFailures = 0;
        ULONGLONG nextProbe = holdStart + kProbeMs;
        ULONGLONG lastProbeLog = 0;
        float lastLoggedFill = -1.0f;

        while (!stopped()) {
            if (!IsWindowStillUsable(window.hwnd)) {
                reason = HoldEnd::WindowClosed;
                break;
            }
            if (!foregroundOkay()) {
                reason = HoldEnd::FocusLost;
                break;
            }

            POINT pinned{};
            if (resolveTarget(pinned)) {
                hold.KeepPinnedAt(pinned.x, pinned.y);
            }

            const ULONGLONG now = GetTickCount64();
            if (now >= nextProbe) {
                nextProbe = now + kProbeMs;
                std::vector<PixelBgra> probePixels;
                int probeWidth = 0;
                int probeHeight = 0;
                if (!CaptureClientArea(window.hwnd, probePixels, probeWidth, probeHeight) ||
                    probeWidth != baselineWidth || probeHeight != baselineHeight) {
                    if (++captureFailures == 1 || captureFailures % 10 == 0) {
                        log.Write(Format(L"probe capture failed dims=%dx%d expected=%dx%d count=%d",
                                         probeWidth, probeHeight, baselineWidth, baselineHeight, captureFailures));
                    }
                } else {
                    captureFailures = 0;
                    // A closing prompt leaves a white page; that must count as gone, not as a
                    // 100% colour change of the button.
                    const ButtonVisualState buttonState =
                        ClassifyButtonState(probePixels.data(), probeWidth, probeHeight, button);
                    const bool panelVisible =
                        buttonState != ButtonVisualState::Absent &&
                        IsPromptPanelStillVisible(probePixels.data(), probeWidth, probeHeight, button);
                    if (!panelVisible) {
                        if (++missingPanelChecks >= 2) {
                            reason = HoldEnd::PromptGone;
                            break;
                        }
                        log.Write(Format(L"probe t=%llums panel=0 check=%d", now - holdStart, missingPanelChecks));
                    } else {
                        missingPanelChecks = 0;
                        std::wstring note;
                        const float fill =
                            tracker.Observe(probePixels, probeWidth, probeHeight, button, now - holdStart, &note);
                        const bool shouldLog = !note.empty() || std::fabs(fill - lastLoggedFill) >= 0.02f ||
                                               now - lastProbeLog >= 1000;
                        if (shouldLog) {
                            lastLoggedFill = fill;
                            lastProbeLog = now;
                            const ButtonColors colors =
                                SampleButtonColors(probePixels.data(), probeWidth, probeHeight, button);
                            log.Write(Format(
                                L"probe t=%llums fill=%.3f panel=1 ref=%s bg=(%u,%u,%u) "
                                L"left=(%u,%u,%u) mid=(%u,%u,%u) right=(%u,%u,%u)%s%s",
                                now - holdStart, fill, tracker.UsingBaseline() ? L"unfilled" : L"pressed",
                                colors.background.r, colors.background.g, colors.background.b,
                                colors.left.r, colors.left.g, colors.left.b,
                                colors.middle.r, colors.middle.g, colors.middle.b,
                                colors.right.r, colors.right.g, colors.right.b,
                                note.empty() ? L"" : L" note=", note.c_str()));
                        }
                        if (fill >= kFullFillThreshold) {
                            if (fullSince == 0) {
                                fullSince = now;
                                log.Write(Format(L"full t=%llums fill=%.3f", now - holdStart, fill));
                                PublishStatus(context, AppPhase::Full, L"Filled to 100%",
                                              L"Complete. Releasing the button in 1 second…", 1.0f);
                            } else if (now - fullSince >= kReleaseDelayMs) {
                                reason = HoldEnd::Filled;
                                break;
                            }
                        } else {
                            if (fullSince != 0) {
                                log.Write(Format(L"fill dropped below threshold t=%llums fill=%.3f",
                                                 now - holdStart, fill));
                            }
                            fullSince = 0;
                            const int percent = std::clamp(static_cast<int>(std::lround(fill * 100.0f)), 0, 100);
                            if (percent != lastPercent) {
                                lastPercent = percent;
                                PublishStatus(context, AppPhase::Holding, L"Holding the button", kHoldingDetail,
                                              static_cast<float>(percent) / 100.0f);
                            }
                        }
                    }
                }
            }

            if (now - holdStart >= kMaxHoldMs) {
                reason = HoldEnd::TimedOut;
                break;
            }
            Sleep(kHoldPollMs);
        }

        const ULONGLONG heldMs = GetTickCount64() - holdStart;
        hold.Release();
        if (stopped()) {
            log.Write(Format(L"stopped while holding held=%llums", heldMs));
            break;
        }

        switch (reason) {
            case HoldEnd::Filled:
                awaitingFreshPrompt = true;
                resetConfirmPolls = 0;
                log.Write(Format(L"release: filled held=%llums", heldMs));
                SetCursorPos(savedCursor.x, savedCursor.y);
                PublishStatus(context, AppPhase::Done, L"All done",
                              L"Button released. Waiting for the next prompt.", 1.0f);
                Sleep(kDoneDisplayMs);
                break;
            case HoldEnd::WindowClosed:
            case HoldEnd::PromptGone:
                awaitingFreshPrompt = true;
                resetConfirmPolls = 0;
                log.Write(Format(L"release: %s held=%llums",
                                 reason == HoldEnd::WindowClosed ? L"window-closed" : L"prompt-gone", heldMs));
                SetCursorPos(savedCursor.x, savedCursor.y);
                PublishStatus(context, AppPhase::Done, L"All done",
                              L"Verification finished. Waiting for the next prompt.", 1.0f);
                Sleep(kDoneDisplayMs);
                break;
            case HoldEnd::FocusLost:
                log.Write(Format(L"release: focus-lost held=%llums %s anchor=%s", heldMs,
                                 ForegroundText(window.hwnd).c_str(), HwndText(focusAnchor).c_str()));
                PublishStatus(context, AppPhase::Searching, L"Waiting for verification",
                              L"The prompt lost focus. Trying again…", 0.0f);
                Sleep(300);
                break;
            case HoldEnd::TimedOut:
                log.Write(Format(L"release: timed-out held=%llums", heldMs));
                PublishStatus(context, AppPhase::Searching, L"Waiting for verification",
                              L"The button didn't fill within 90 seconds. Trying again…", 0.0f);
                Sleep(kRetryCooldownMs);
                break;
            case HoldEnd::None:
            default:
                log.Write(Format(L"release: none held=%llums", heldMs));
                break;
        }
    }

    log.Write(L"watcher stop");
    ForceReleaseInjectedLeftButton();
}
