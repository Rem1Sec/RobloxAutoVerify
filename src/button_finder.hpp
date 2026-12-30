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

#include <cstdint>
#include <optional>
#include <vector>

struct PixelBgra {
    std::uint8_t b = 0;
    std::uint8_t g = 0;
    std::uint8_t r = 0;
    std::uint8_t a = 0;
};

struct ButtonRect {
    int left = 0;
    int top = 0;
    int right = 0;   // exclusive
    int bottom = 0;  // exclusive

    [[nodiscard]] int Width() const noexcept { return right - left; }
    [[nodiscard]] int Height() const noexcept { return bottom - top; }
};

// Pure: scans a top-down BGRA buffer of a window's client area and returns the hold button's rect
// in client pixels, or nullopt when the Security hold prompt is not present.
std::optional<ButtonRect> FindHoldButton(const PixelBgra* pixels, int width, int height);

// Pure: checks whether the white prompt panel surrounding a previously located button is still visible.
bool IsPromptPanelStillVisible(const PixelBgra* pixels, int width, int height, const ButtonRect& button);

// What the button interior currently looks like, judged by its dominant colour.
enum class ButtonVisualState {
    Absent,    // not a hold-button background (for example a blank white page)
    Unfilled,  // navy/indigo default background
    Filled,    // bright blue fill dominates the interior
};

// Pure: classifies the button interior using its dominant colour. Captured Roblox colours:
// unfilled background (35,54,121), fully filled (51,95,255).
ButtonVisualState ClassifyButtonState(const PixelBgra* frame, int width, int height, const ButtonRect& button);

// Pure: estimates how much of the button's plain background changed relative to a reference
// frame, 0.0 .. 1.0. Any visible colour shift counts (brighter, darker or hue change), so the
// result does not depend on which colour the fill uses. Label glyphs and their anti-aliased
// edges are identified from the reference frame and excluded from the sample.
float MeasureButtonChange(const PixelBgra* reference, const PixelBgra* current, int width, int height,
                          const ButtonRect& button);

// Median colours of the button interior: whole interior plus left/middle/right thirds.
// Diagnostics only (never used to decide when to release).
struct ButtonColors {
    PixelBgra background;
    PixelBgra left;
    PixelBgra middle;
    PixelBgra right;
};

ButtonColors SampleButtonColors(const PixelBgra* frame, int width, int height, const ButtonRect& button);

// Captures the on-screen client area of hwnd into a top-down BGRA buffer.
// Fails instead of returning a partial capture when the client area is off-screen.
bool CaptureClientArea(HWND hwnd, std::vector<PixelBgra>& pixels, int& width, int& height);
