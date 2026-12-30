#include "app_state.hpp"
#include "input_sender.hpp"
#include "watcher.hpp"

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>

namespace {

constexpr UINT_PTR kTickTimerId = 1;
constexpr UINT kTickMs = 40;

constexpr COLORREF kBackgroundTop = RGB(18, 22, 32);
constexpr COLORREF kBackgroundBottom = RGB(9, 11, 17);
constexpr COLORREF kCard = RGB(21, 25, 36);
constexpr COLORREF kCardBorder = RGB(39, 46, 63);
constexpr COLORREF kTrack = RGB(33, 40, 55);
constexpr COLORREF kAccent = RGB(88, 132, 255);
constexpr COLORREF kSuccess = RGB(64, 214, 148);
constexpr COLORREF kIdleDot = RGB(116, 127, 150);
constexpr COLORREF kTextPrimary = RGB(244, 247, 252);
constexpr COLORREF kTextSecondary = RGB(150, 161, 184);
constexpr COLORREF kTextMuted = RGB(104, 114, 136);
constexpr COLORREF kKeycapFill = RGB(30, 36, 50);
constexpr COLORREF kKeycapBorder = RGB(52, 61, 82);

// DWM window attributes that are not in every SDK header version.
constexpr DWORD kDwmUseImmersiveDarkMode = 20;
constexpr DWORD kDwmUseImmersiveDarkModeBefore20H1 = 19;
constexpr DWORD kDwmWindowCornerPreference = 33;
constexpr DWORD kDwmBorderColor = 34;
constexpr DWORD kDwmCaptionColor = 35;
constexpr DWORD kDwmTextColor = 36;
constexpr DWORD kDwmCornerRound = 2;

constexpr wchar_t kWindowClass[] = L"RobloxAutoVerifyWindow";
constexpr wchar_t kWindowTitle[] = L"Security AutoHold";

constexpr int kClientWidthDip = 400;
constexpr int kClientHeightDip = 236;

int ScaleDip(int value, UINT dpi) {
    return MulDiv(value, static_cast<int>(dpi), 96);
}

COLORREF Blend(COLORREF from, COLORREF to, float t) {
    const auto mix = [t](int a, int b) {
        const float value = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * t;
        return static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(value)), 0, 255));
    };
    return RGB(mix(GetRValue(from), GetRValue(to)),
               mix(GetGValue(from), GetGValue(to)),
               mix(GetBValue(from), GetBValue(to)));
}

class FontResource {
public:
    FontResource(int pixelSize, int weight, UINT dpi) {
        LOGFONTW font{};
        font.lfHeight = -ScaleDip(pixelSize, dpi);
        font.lfWeight = weight;
        font.lfQuality = CLEARTYPE_QUALITY;
        lstrcpynW(font.lfFaceName, L"Segoe UI", LF_FACESIZE);
        handle_ = CreateFontIndirectW(&font);
    }

    ~FontResource() {
        if (handle_) {
            DeleteObject(handle_);
        }
    }

    FontResource(const FontResource&) = delete;
    FontResource& operator=(const FontResource&) = delete;

    [[nodiscard]] HFONT Get() const noexcept { return handle_; }

private:
    HFONT handle_ = nullptr;
};

void DrawLabel(HDC dc, HFONT font, COLORREF color, RECT rect, const std::wstring& text,
               UINT format, int tracking = 0) {
    if (!font) {
        return;
    }
    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, font));
    const int oldTracking = SetTextCharacterExtra(dc, tracking);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, format | DT_NOPREFIX);
    SetTextCharacterExtra(dc, oldTracking);
    SelectObject(dc, oldFont);
}

void PaintRoundedRect(HDC dc, const RECT& rect, int radius, COLORREF color) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) {
        return;
    }
    HBRUSH brush = CreateSolidBrush(color);
    if (!brush) {
        return;
    }
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
}

void PaintRoundedPanel(HDC dc, const RECT& rect, int radius, COLORREF fill, COLORREF border) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) {
        return;
    }
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    if (!brush || !pen) {
        if (pen) {
            DeleteObject(pen);
        }
        if (brush) {
            DeleteObject(brush);
        }
        return;
    }
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

void PaintStatusDot(HDC dc, int centerX, int centerY, int radius, COLORREF color) {
    if (radius <= 0) {
        return;
    }
    HBRUSH brush = CreateSolidBrush(color);
    if (!brush) {
        return;
    }
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, centerX - radius, centerY - radius, centerX + radius, centerY + radius);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
}

COLOR16 ExpandChannel(BYTE channel) noexcept {
    // Full-range 8-bit -> 16-bit colour expansion.
    return static_cast<COLOR16>(static_cast<unsigned int>(channel) * 257u);
}

void PaintBackdrop(HDC dc, int width, int height, COLORREF top, COLORREF bottom) {
    TRIVERTEX vertices[2]{};
    vertices[0].x = 0;
    vertices[0].y = 0;
    vertices[0].Red = ExpandChannel(GetRValue(top));
    vertices[0].Green = ExpandChannel(GetGValue(top));
    vertices[0].Blue = ExpandChannel(GetBValue(top));
    vertices[0].Alpha = 0xFF00;
    vertices[1].x = width;
    vertices[1].y = height;
    vertices[1].Red = ExpandChannel(GetRValue(bottom));
    vertices[1].Green = ExpandChannel(GetGValue(bottom));
    vertices[1].Blue = ExpandChannel(GetBValue(bottom));
    vertices[1].Alpha = 0xFF00;
    GRADIENT_RECT gradient{0, 1};

    if (!GradientFill(dc, vertices, 2, &gradient, 1, GRADIENT_FILL_RECT_V)) {
        RECT client{0, 0, width, height};
        HBRUSH brush = CreateSolidBrush(top);
        if (brush) {
            FillRect(dc, &client, brush);
            DeleteObject(brush);
        }
    }
}

float TargetFillFor(const AppStatus& status) {
    switch (status.phase) {
        case AppPhase::Holding:
            return std::clamp(status.fill, 0.0f, 1.0f);
        case AppPhase::Full:
        case AppPhase::Done:
            return 1.0f;
        case AppPhase::Detected:
        case AppPhase::Searching:
        default:
            return 0.0f;
    }
}

bool IsPulsingPhase(AppPhase phase) {
    return phase == AppPhase::Searching || phase == AppPhase::Detected ||
           phase == AppPhase::Holding;
}

void PaintWindow(HWND hwnd, const StatusBoard& board, float displayedFill, float pulseTime) {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    if (!dc) {
        return;
    }

    RECT client{};
    GetClientRect(hwnd, &client);
    const int width = client.right;
    const int height = client.bottom;
    if (width <= 0 || height <= 0) {
        EndPaint(hwnd, &paint);
        return;
    }

    HDC memoryDc = CreateCompatibleDC(dc);
    HBITMAP backBuffer = CreateCompatibleBitmap(dc, width, height);
    if (!memoryDc || !backBuffer) {
        if (backBuffer) {
            DeleteObject(backBuffer);
        }
        if (memoryDc) {
            DeleteDC(memoryDc);
        }
        EndPaint(hwnd, &paint);
        return;
    }

    HGDIOBJ oldBitmap = SelectObject(memoryDc, backBuffer);
    PaintBackdrop(memoryDc, width, height, kBackgroundTop, kBackgroundBottom);

    const UINT dpi = GetDpiForWindow(hwnd);
    const auto S = [dpi](int value) { return ScaleDip(value, dpi); };

    const RECT card{S(14), S(14), width - S(14), height - S(14)};
    PaintRoundedPanel(memoryDc, card, S(16), kCard, kCardBorder);

    const int contentLeft = card.left + S(22);
    const int contentRight = card.right - S(22);

    const AppStatus status = board.Get();
    const float pulse = 0.5f + 0.5f * std::sin(pulseTime);

    FontResource brandFont(11, FW_SEMIBOLD, dpi);
    FontResource keyFont(10, FW_SEMIBOLD, dpi);
    FontResource hintFont(12, FW_NORMAL, dpi);
    FontResource headlineFont(26, FW_SEMIBOLD, dpi);
    FontResource detailFont(13, FW_NORMAL, dpi);
    FontResource captionFont(10, FW_SEMIBOLD, dpi);
    FontResource valueFont(17, FW_SEMIBOLD, dpi);

    // Header: status dot + brand on the left, "Exit [F8]" hint on the right.
    const int headerTop = card.top + S(22);
    const int headerHeight = S(20);

    COLORREF dotColor = kIdleDot;
    if (status.phase == AppPhase::Detected || status.phase == AppPhase::Holding) {
        dotColor = kAccent;
    } else if (status.phase == AppPhase::Full || status.phase == AppPhase::Done) {
        dotColor = kSuccess;
    }
    const bool pulsing = IsPulsingPhase(status.phase);
    const float haloMix = pulsing ? 0.16f + 0.16f * pulse : 0.26f;
    const int dotCenterX = contentLeft + S(6);
    const int dotCenterY = headerTop + headerHeight / 2;
    PaintStatusDot(memoryDc, dotCenterX, dotCenterY, S(8), Blend(kCard, dotColor, haloMix));
    PaintStatusDot(memoryDc, dotCenterX, dotCenterY, S(4), dotColor);

    const RECT brandRect{contentLeft + S(22), headerTop, contentRight - S(120),
                         headerTop + headerHeight};
    DrawLabel(memoryDc, brandFont.Get(), kTextSecondary, brandRect, L"SECURITY AUTOHOLD",
              DT_SINGLELINE | DT_VCENTER | DT_LEFT, S(1));

    const int keyWidth = S(30);
    const int keyHeight = S(20);
    const RECT keyRect{contentRight - keyWidth, headerTop, contentRight, headerTop + keyHeight};
    PaintRoundedPanel(memoryDc, keyRect, S(6), kKeycapFill, kKeycapBorder);
    RECT keyTextRect = keyRect;
    DrawLabel(memoryDc, keyFont.Get(), kTextSecondary, keyTextRect, L"F8",
              DT_SINGLELINE | DT_VCENTER | DT_CENTER);

    const RECT hintRect{contentLeft + S(100), headerTop, keyRect.left - S(7),
                        headerTop + headerHeight};
    DrawLabel(memoryDc, hintFont.Get(), kTextMuted, hintRect, L"Exit",
              DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

    // Headline and explanation.
    const RECT headlineRect{contentLeft, card.top + S(54), contentRight, card.top + S(90)};
    DrawLabel(memoryDc, headlineFont.Get(), kTextPrimary, headlineRect, status.headline,
              DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

    const RECT detailRect{contentLeft, card.top + S(94), contentRight, card.top + S(134)};
    DrawLabel(memoryDc, detailFont.Get(), kTextSecondary, detailRect, status.detail,
              DT_WORDBREAK | DT_LEFT | DT_TOP | DT_EDITCONTROL);

    // Fill readout: caption on the left, live value on the right.
    const int captionTop = card.top + S(144);
    const int captionHeight = S(22);
    const RECT captionRect{contentLeft, captionTop, contentRight, captionTop + captionHeight};
    DrawLabel(memoryDc, captionFont.Get(), kTextMuted, captionRect, L"BUTTON FILL",
              DT_SINGLELINE | DT_VCENTER | DT_LEFT, S(1));

    const float shownFill = std::clamp(displayedFill, 0.0f, 1.0f);
    const int percent =
        std::clamp(static_cast<int>(std::lround(shownFill * 100.0f)), 0, 100);
    std::wstring valueText = L"—";
    COLORREF valueColor = kTextMuted;
    switch (status.phase) {
        case AppPhase::Detected:
            valueText = L"0%";
            valueColor = kAccent;
            break;
        case AppPhase::Holding:
            valueText = std::to_wstring(percent) + L"%";
            valueColor = kAccent;
            break;
        case AppPhase::Full:
            valueText = L"100%";
            valueColor = kSuccess;
            break;
        case AppPhase::Done:
            valueText = L"DONE";
            valueColor = kSuccess;
            break;
        case AppPhase::Searching:
        default:
            break;
    }
    DrawLabel(memoryDc, valueFont.Get(), valueColor, captionRect, valueText,
              DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

    // Progress bar.
    const int barHeight = S(10);
    const int barTop = card.top + S(170);
    const RECT trackRect{contentLeft, barTop, contentRight, barTop + barHeight};
    PaintRoundedRect(memoryDc, trackRect, barHeight / 2, kTrack);
    if (shownFill > 0.0f) {
        const int trackWidth = contentRight - contentLeft;
        int fillWidth =
            static_cast<int>(std::lround(shownFill * static_cast<float>(trackWidth)));
        fillWidth = std::clamp(fillWidth, barHeight, trackWidth);
        const bool complete = status.phase == AppPhase::Full || status.phase == AppPhase::Done;
        const RECT fillRect{contentLeft, barTop, contentLeft + fillWidth, barTop + barHeight};
        PaintRoundedRect(memoryDc, fillRect, barHeight / 2, complete ? kSuccess : kAccent);
    }

    BitBlt(dc, 0, 0, width, height, memoryDc, 0, 0, SRCCOPY);
    SelectObject(memoryDc, oldBitmap);
    DeleteObject(backBuffer);
    DeleteDC(memoryDc);
    EndPaint(hwnd, &paint);
}

struct App {
    HWND hwnd = nullptr;
    StatusBoard board;
    std::atomic<bool> stopRequested{false};
    std::thread worker;
    float displayedFill = 0.0f;
    float pulseTime = 0.0f;
};

App* AppFromWindow(HWND hwnd) {
    return reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

void ApplyWindowChrome(HWND hwnd) {
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, kDwmUseImmersiveDarkModeBefore20H1, &dark, sizeof(dark));

    const DWORD cornerPreference = kDwmCornerRound;
    DwmSetWindowAttribute(hwnd, kDwmWindowCornerPreference, &cornerPreference,
                          sizeof(cornerPreference));

    const COLORREF captionColor = kBackgroundTop;
    DwmSetWindowAttribute(hwnd, kDwmCaptionColor, &captionColor, sizeof(captionColor));
    const COLORREF borderColor = kCardBorder;
    DwmSetWindowAttribute(hwnd, kDwmBorderColor, &borderColor, sizeof(borderColor));
    const COLORREF captionText = kTextPrimary;
    DwmSetWindowAttribute(hwnd, kDwmTextColor, &captionText, sizeof(captionText));
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    App* app = AppFromWindow(hwnd);

    switch (message) {
        case WM_NCCREATE: {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            app = static_cast<App*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
            if (app) {
                app->hwnd = hwnd;
            }
            return TRUE;
        }
        case WM_CREATE: {
            ApplyWindowChrome(hwnd);
            SetTimer(hwnd, kTickTimerId, kTickMs, nullptr);
            return 0;
        }
        case kStatusMessage:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (app) {
                PaintWindow(hwnd, app->board, app->displayedFill, app->pulseTime);
            }
            return 0;
        case WM_TIMER:
            if (wParam == kTickTimerId && app) {
                if ((GetAsyncKeyState(VK_F8) & 0x8000) != 0) {
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
                }

                const AppStatus status = app->board.Get();
                const float target = TargetFillFor(status);
                const float before = app->displayedFill;
                app->displayedFill += (target - app->displayedFill) * 0.22f;
                if (std::fabs(target - app->displayedFill) < 0.002f) {
                    app->displayedFill = target;
                }
                const bool fillMoving = std::fabs(app->displayedFill - before) > 0.0005f;

                const bool pulsing = IsPulsingPhase(status.phase);
                if (pulsing) {
                    app->pulseTime += 0.16f;
                    if (app->pulseTime > 6.2831853f) {
                        app->pulseTime -= 6.2831853f;
                    }
                }
                if (fillMoving || pulsing) {
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        case WM_DPICHANGED: {
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }
        case WM_CLOSE:
            if (app) {
                app->stopRequested.store(true);
                ForceReleaseInjectedLeftButton();
                if (app->worker.joinable()) {
                    app->worker.join();
                }
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (app) {
                app->hwnd = nullptr;
            }
            KillTimer(hwnd, kTickTimerId);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previousInstance, PWSTR commandLine, int showCommand) {
    (void)previousInstance;
    (void)commandLine;
    (void)showCommand;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&windowClass)) {
        return 1;
    }

    App app;
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const DWORD exStyle = 0;
    const UINT dpi = GetDpiForSystem();
    RECT windowRect{0, 0, ScaleDip(kClientWidthDip, dpi), ScaleDip(kClientHeightDip, dpi)};
    AdjustWindowRectExForDpi(&windowRect, style, FALSE, exStyle, dpi);
    const int windowWidth = windowRect.right - windowRect.left;
    const int windowHeight = windowRect.bottom - windowRect.top;

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int margin = ScaleDip(24, dpi);
    const int x = workArea.right - windowWidth - margin;
    const int y = workArea.bottom - windowHeight - margin;

    HWND hwnd = CreateWindowExW(exStyle, kWindowClass, kWindowTitle, style, x, y,
                                windowWidth, windowHeight, nullptr, nullptr, instance, &app);
    if (!hwnd) {
        return 1;
    }
    app.hwnd = hwnd;
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    WatcherContext context;
    context.processNeedle = L"roblox";
    context.stopRequested = &app.stopRequested;
    context.board = &app.board;
    context.notifyWindow = hwnd;
    app.worker = std::thread(RunWatcher, context);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    app.stopRequested.store(true);
    ForceReleaseInjectedLeftButton();
    if (app.worker.joinable()) {
        app.worker.join();
    }
    return 0;
}
