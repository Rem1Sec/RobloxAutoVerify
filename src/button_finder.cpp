#include "button_finder.hpp"

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace {

constexpr int Red(const PixelBgra& p) noexcept { return p.r; }
constexpr int Green(const PixelBgra& p) noexcept { return p.g; }
constexpr int Blue(const PixelBgra& p) noexcept { return p.b; }

// The unfilled hold button is a wide navy/indigo bar with white text on a white panel.
constexpr bool IsHoldButtonBlue(const PixelBgra& p) noexcept {
    return p.b >= 70 &&
           p.r <= 160 &&
           p.g <= 170 &&
           p.b > Red(p) + 25 &&
           p.b > Green(p) + 15;
}

constexpr bool IsPanelWhite(const PixelBgra& p) noexcept {
    return p.r >= 225 && p.g >= 225 && p.b >= 225;
}

// A hold button interior whose dominant colour has at least this much blue is the bright
// completed fill. The captured unfilled background is (35,54,121) and the full fill is
// (51,95,255); the threshold sits well between them.
constexpr int kFilledMinBlue = 200;

// Minimum RGB distance that counts as a real colour change, not capture noise.
constexpr int kChangeMinDistanceSquared = 30 * 30;

// A pixel counts as plain button background when every channel is within this distance of the
// background median. Label glyphs and their anti-aliased fringe fall outside and are skipped.
constexpr int kBackgroundMatchTolerance = 14;

struct RowSpan {
    int count = 0;
    int first = -1;
    int last = -1;
};

struct Interior {
    int left = 0;
    int top = 0;
    int right = 0;   // exclusive
    int bottom = 0;  // exclusive
};

// Button rect minus rounded ends and a thin border/glow band, clamped to the frame.
Interior ButtonInterior(const ButtonRect& button, int width, int height) {
    const int insetX = std::max(2, button.Height() / 6);
    const int insetY = std::max(1, button.Height() / 10);
    Interior interior;
    interior.left = std::clamp(button.left + insetX, 0, width);
    interior.right = std::clamp(button.right - insetX, 0, width);
    interior.top = std::clamp(button.top + insetY, 0, height);
    interior.bottom = std::clamp(button.bottom - insetY, 0, height);
    return interior;
}

int ChannelSpread(const PixelBgra& a, const PixelBgra& b) noexcept {
    return std::max({std::abs(static_cast<int>(a.r) - static_cast<int>(b.r)),
                     std::abs(static_cast<int>(a.g) - static_cast<int>(b.g)),
                     std::abs(static_cast<int>(a.b) - static_cast<int>(b.b))});
}

// Largest uniformly coloured area of a rectangle (quantised 4 bits per channel, averaged inside
// the winning bin). Unlike a median this stays on the plain button background even while a fill
// bar covers up to just under half of the button.
PixelBgra DominantColor(const PixelBgra* frame, int width, int x0, int x1, int y0, int y1) {
    PixelBgra result;
    if (x1 <= x0 || y1 <= y0) {
        return result;
    }
    struct Bin {
        int count = 0;
        int sumR = 0;
        int sumG = 0;
        int sumB = 0;
    };
    std::vector<Bin> bins(16 * 16 * 16);
    for (int y = y0; y < y1; ++y) {
        const PixelBgra* row = frame + static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = x0; x < x1; ++x) {
            const PixelBgra& p = row[x];
            const size_t key = (static_cast<size_t>(p.r >> 4) << 8) |
                               (static_cast<size_t>(p.g >> 4) << 4) |
                               static_cast<size_t>(p.b >> 4);
            Bin& bin = bins[key];
            ++bin.count;
            bin.sumR += p.r;
            bin.sumG += p.g;
            bin.sumB += p.b;
        }
    }
    const Bin* best = nullptr;
    for (const Bin& bin : bins) {
        if (bin.count > 0 && (!best || bin.count > best->count)) {
            best = &bin;
        }
    }
    if (best) {
        result.r = static_cast<std::uint8_t>(best->sumR / best->count);
        result.g = static_cast<std::uint8_t>(best->sumG / best->count);
        result.b = static_cast<std::uint8_t>(best->sumB / best->count);
        result.a = 0xFF;
    }
    return result;
}

PixelBgra MedianInRect(const PixelBgra* frame, int width, int x0, int x1, int y0, int y1) {
    PixelBgra median;
    if (x1 <= x0 || y1 <= y0) {
        return median;
    }
    const size_t count = static_cast<size_t>(x1 - x0) * static_cast<size_t>(y1 - y0);
    std::vector<std::uint8_t> reds;
    std::vector<std::uint8_t> greens;
    std::vector<std::uint8_t> blues;
    reds.reserve(count);
    greens.reserve(count);
    blues.reserve(count);
    for (int y = y0; y < y1; ++y) {
        const PixelBgra* row = frame + static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = x0; x < x1; ++x) {
            reds.push_back(row[x].r);
            greens.push_back(row[x].g);
            blues.push_back(row[x].b);
        }
    }
    if (reds.empty()) {
        return median;
    }
    const size_t middle = reds.size() / 2;
    std::nth_element(reds.begin(), reds.begin() + static_cast<std::ptrdiff_t>(middle), reds.end());
    std::nth_element(greens.begin(), greens.begin() + static_cast<std::ptrdiff_t>(middle), greens.end());
    std::nth_element(blues.begin(), blues.begin() + static_cast<std::ptrdiff_t>(middle), blues.end());
    median.r = reds[middle];
    median.g = greens[middle];
    median.b = blues[middle];
    median.a = 0xFF;
    return median;
}

} // namespace

bool IsPromptPanelStillVisible(const PixelBgra* pixels, int width, int height, const ButtonRect& button) {
    if (!pixels || width <= 0 || height <= 0 || button.Width() <= 2 || button.Height() <= 2) {
        return false;
    }

    const int margin = std::max(8, button.Height() / 2);
    const int centerX = (button.left + button.right) / 2;
    const int centerY = (button.top + button.bottom) / 2;

    int samples = 0;
    int whiteHits = 0;
    const auto sample = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return;
        }
        ++samples;
        const size_t index = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
        if (IsPanelWhite(pixels[index])) {
            ++whiteHits;
        }
    };

    sample(button.left - margin, centerY);
    sample(button.right - 1 + margin, centerY);
    sample(centerX, button.top - margin);
    sample(centerX, button.bottom - 1 + margin);
    sample(button.left - margin, button.top - margin);
    sample(button.right - 1 + margin, button.top - margin);

    return samples >= 4 && whiteHits >= 4;
}

std::optional<ButtonRect> FindHoldButton(const PixelBgra* pixels, int width, int height) {
    if (!pixels || width < 40 || height < 40) {
        return std::nullopt;
    }

    const int scanHeight = std::min(height, std::max(height * 3 / 5, 40));
    const int minRowPixels = std::max(12, width / 20);
    const int minBandHeight = std::max(6, height / 50);
    const int maxBandHeight = std::max(minBandHeight, height / 3);

    std::vector<RowSpan> rows(static_cast<size_t>(scanHeight));
    for (int y = 0; y < scanHeight; ++y) {
        const PixelBgra* row = pixels + static_cast<size_t>(y) * static_cast<size_t>(width);
        RowSpan& span = rows[static_cast<size_t>(y)];
        for (int x = 0; x < width; ++x) {
            if (IsHoldButtonBlue(row[x])) {
                ++span.count;
                if (span.first < 0) {
                    span.first = x;
                }
                span.last = x;
            }
        }
    }

    std::vector<int> columnCounts(static_cast<size_t>(width), 0);
    std::optional<ButtonRect> best;
    long long bestScore = -1;

    int y = 0;
    while (y < scanHeight) {
        while (y < scanHeight && rows[static_cast<size_t>(y)].count < minRowPixels) {
            ++y;
        }
        const int top = y;
        while (y < scanHeight && rows[static_cast<size_t>(y)].count >= minRowPixels) {
            ++y;
        }
        const int bottom = y; // exclusive
        const int bandHeight = bottom - top;
        if (bandHeight < minBandHeight || bandHeight > maxBandHeight) {
            continue;
        }

        std::fill(columnCounts.begin(), columnCounts.end(), 0);
        long long bluePixels = 0;
        for (int yy = top; yy < bottom; ++yy) {
            const RowSpan& span = rows[static_cast<size_t>(yy)];
            if (span.first < 0) {
                continue;
            }
            const PixelBgra* row = pixels + static_cast<size_t>(yy) * static_cast<size_t>(width);
            for (int x = span.first; x <= span.last; ++x) {
                if (IsHoldButtonBlue(row[x])) {
                    ++columnCounts[static_cast<size_t>(x)];
                    ++bluePixels;
                }
            }
        }

        const int minColumnPixels = std::max(1, bandHeight / 4);
        int left = width;
        int right = -1;
        for (int x = 0; x < width; ++x) {
            if (columnCounts[static_cast<size_t>(x)] >= minColumnPixels) {
                left = std::min(left, x);
                right = std::max(right, x);
            }
        }
        if (right < left) {
            continue;
        }

        const int buttonWidth = right - left + 1;
        const int buttonHeight = bottom - top;
        if (buttonWidth < width / 5) {
            continue;
        }
        if (buttonWidth < buttonHeight * 2) {
            continue;
        }

        if (bluePixels > bestScore) {
            bestScore = bluePixels;
            best = ButtonRect{left, top, right + 1, bottom};
        }
    }

    if (!best) {
        return std::nullopt;
    }

    const int centerX = (best->left + best->right) / 2;
    const int centerY = (best->top + best->bottom) / 2;
    const size_t centerIndex = static_cast<size_t>(centerY) * static_cast<size_t>(width) +
                               static_cast<size_t>(centerX);
    if (!IsHoldButtonBlue(pixels[centerIndex])) {
        return std::nullopt;
    }
    if (!IsPromptPanelStillVisible(pixels, width, height, *best)) {
        return std::nullopt;
    }
    return best;
}

float MeasureButtonChange(const PixelBgra* reference, const PixelBgra* current,
                          int width, int height, const ButtonRect& button) {
    if (!reference || !current || width <= 0 || height <= 0 ||
        button.Width() < 10 || button.Height() < 8) {
        return 0.0f;
    }

    const Interior interior = ButtonInterior(button, width, height);
    const int spanWidth = interior.right - interior.left;
    const int spanHeight = interior.bottom - interior.top;
    if (spanWidth < 4 || spanHeight < 2) {
        return 0.0f;
    }

    // The dominant colour of the reference interior is the plain button background: the label
    // is a minority of pixels. Pixels close to that colour form the sample set, so a colour
    // change of the label (press styling) cannot be mistaken for fill progress.
    const PixelBgra background =
        DominantColor(reference, width, interior.left, interior.right, interior.top, interior.bottom);

    constexpr int kSampleRows = 8;
    int totalSamples = 0;
    int changedSamples = 0;
    for (int row = 0; row < kSampleRows; ++row) {
        const int y = interior.top + (spanHeight - 1) * row / (kSampleRows - 1);
        const size_t rowOffset = static_cast<size_t>(y) * static_cast<size_t>(width);
        const PixelBgra* beforeRow = reference + rowOffset;
        const PixelBgra* afterRow = current + rowOffset;
        for (int x = interior.left; x < interior.right; ++x) {
            const PixelBgra& before = beforeRow[x];
            if (ChannelSpread(before, background) > kBackgroundMatchTolerance) {
                continue; // label glyph or anti-aliased edge, not plain button background
            }
            ++totalSamples;
            const PixelBgra& after = afterRow[x];
            const int dr = static_cast<int>(after.r) - static_cast<int>(before.r);
            const int dg = static_cast<int>(after.g) - static_cast<int>(before.g);
            const int db = static_cast<int>(after.b) - static_cast<int>(before.b);
            if (dr * dr + dg * dg + db * db >= kChangeMinDistanceSquared) {
                ++changedSamples;
            }
        }
    }

    if (totalSamples <= 0) {
        return 0.0f;
    }
    return std::clamp(static_cast<float>(changedSamples) / static_cast<float>(totalSamples), 0.0f, 1.0f);
}

ButtonVisualState ClassifyButtonState(const PixelBgra* frame, int width, int height, const ButtonRect& button) {
    if (!frame || width <= 0 || height <= 0 || button.Width() < 4 || button.Height() < 4) {
        return ButtonVisualState::Absent;
    }
    const Interior interior = ButtonInterior(button, width, height);
    if (interior.right <= interior.left || interior.bottom <= interior.top) {
        return ButtonVisualState::Absent;
    }
    const PixelBgra background = DominantColor(frame, width, interior.left, interior.right, interior.top,
                                               interior.bottom);
    if (!IsHoldButtonBlue(background)) {
        return ButtonVisualState::Absent;
    }
    return background.b >= kFilledMinBlue ? ButtonVisualState::Filled : ButtonVisualState::Unfilled;
}

ButtonColors SampleButtonColors(const PixelBgra* frame, int width, int height, const ButtonRect& button) {
    ButtonColors colors;
    if (!frame || width <= 0 || height <= 0 || button.Width() < 4 || button.Height() < 4) {
        return colors;
    }
    const Interior interior = ButtonInterior(button, width, height);
    if (interior.right <= interior.left || interior.bottom <= interior.top) {
        return colors;
    }
    colors.background = DominantColor(frame, width, interior.left, interior.right, interior.top, interior.bottom);
    const int span = interior.right - interior.left;
    const int third = std::max(1, span / 3);
    colors.left = MedianInRect(frame, width, interior.left, interior.left + third, interior.top, interior.bottom);
    colors.middle = MedianInRect(frame, width, interior.left + third, interior.left + 2 * third,
                                 interior.top, interior.bottom);
    colors.right = MedianInRect(frame, width, interior.left + 2 * third, interior.right, interior.top, interior.bottom);
    return colors;
}

bool CaptureClientArea(HWND hwnd, std::vector<PixelBgra>& pixels, int& width, int& height) {
    pixels.clear();
    width = 0;
    height = 0;

    RECT client{};
    if (!GetClientRect(hwnd, &client)) {
        return false;
    }
    const int w = client.right - client.left;
    const int h = client.bottom - client.top;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        return false;
    }

    POINT origin{0, 0};
    if (!ClientToScreen(hwnd, &origin)) {
        return false;
    }

    const RECT clientOnScreen{origin.x, origin.y, origin.x + w, origin.y + h};
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) {
        return false;
    }
    const RECT virtualScreen{vx, vy, vx + vw, vy + vh};
    RECT clipped{};
    if (!IntersectRect(&clipped, &clientOnScreen, &virtualScreen)) {
        return false;
    }
    if (!EqualRect(&clipped, &clientOnScreen)) {
        return false; // partial capture = failure
    }

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) {
        return false;
    }
    HDC memoryDc = CreateCompatibleDC(screenDc);
    if (!memoryDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h; // top-down rows
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screenDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap || !bits) {
        if (bitmap) {
            DeleteObject(bitmap);
        }
        DeleteDC(memoryDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ previous = SelectObject(memoryDc, bitmap);
    const BOOL copied = BitBlt(memoryDc, 0, 0, w, h, screenDc, origin.x, origin.y, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    SelectObject(memoryDc, previous);

    if (copied) {
        const auto* source = static_cast<const PixelBgra*>(bits);
        pixels.assign(source, source + static_cast<size_t>(w) * static_cast<size_t>(h));
        width = w;
        height = h;
    }

    DeleteObject(bitmap);
    DeleteDC(memoryDc);
    ReleaseDC(nullptr, screenDc);
    return copied != FALSE;
}
