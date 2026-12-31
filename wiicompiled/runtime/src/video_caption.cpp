// mkw100: see video_caption.h. Slanted letters with a dark edge, like the game's own numbers, from a heavy font of the system.

#include "video_caption.h"

#include "runtime_log.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <vector>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include <imstb_truetype.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace VideoCaption {
namespace {

constexpr const char* kFonts[] = {
    "C:/Windows/Fonts/ariblk.ttf", "C:/Windows/Fonts/arialbd.ttf", "/System/Library/Fonts/Supplemental/Arial Black.ttf",
    "/System/Library/Fonts/Supplemental/Arial Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
};
constexpr float kSlant = 0.18f;

struct Colour { uint8_t y, u, v; };
constexpr Colour kDark{20, 128, 128}, kYellow{210, 16, 146}, kWhite{235, 128, 128}, kRed{82, 90, 240};

struct Font {
    std::vector<uint8_t> file;
    stbtt_fontinfo info{};
    bool good = false;
    Font() {
        for (const char* path : kFonts) {
            std::ifstream in(path, std::ios::binary);
            if (!in) continue;
            file.assign(std::istreambuf_iterator<char>(in), {});
            good = !file.empty() && stbtt_InitFont(&info, file.data(), stbtt_GetFontOffsetForIndex(file.data(), 0)) != 0;
            if (good) return;
        }
        RT_LOGF("recorder", "no font found for the writing on videos\n");
    }
};

// The writing as two masks: the letters, and the letters with their edge.
struct Mask {
    std::string text;
    int size = 0, width = 0, height = 0;
    std::vector<uint8_t> letters, edge;
};

Mask Make(const Font& font, const std::string& text, int size) {
    Mask mask{.text = text, .size = size};
    const float scale = stbtt_ScaleForPixelHeight(&font.info, float(size));
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&font.info, &ascent, &descent, &gap);
    const int border = std::max(size / 12, 2), above = int(std::ceil(float(ascent) * scale)), tall = above + int(std::ceil(float(-descent) * scale));
    float pen = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        int advance = 0, bearing = 0;
        stbtt_GetCodepointHMetrics(&font.info, uint8_t(text[i]), &advance, &bearing);
        pen += float(advance) * scale;
    }
    mask.width = (int(pen) + int(kSlant * float(tall)) + 4 * border + 1) & ~1;
    mask.height = (tall + 2 * border + 1) & ~1;
    mask.letters.assign(size_t(mask.width) * size_t(mask.height), 0);
    pen = float(border);
    for (const char letter : text) {
        int w = 0, h = 0, left = 0, top = 0, advance = 0, bearing = 0;
        stbtt_GetCodepointHMetrics(&font.info, uint8_t(letter), &advance, &bearing);
        uint8_t* const bitmap = stbtt_GetCodepointBitmap(&font.info, scale, scale, uint8_t(letter), &w, &h, &left, &top);
        for (int row = 0; bitmap != nullptr && row < h; ++row) {
            const int y = border + above + top + row, shift = int(kSlant * float(tall - (above + top + row)));
            for (int column = 0; column < w; ++column) {
                const int x = int(pen) + left + column + shift;
                if (x < 0 || y < 0 || x >= mask.width || y >= mask.height) continue;
                uint8_t& to = mask.letters[size_t(y) * size_t(mask.width) + size_t(x)];
                to = std::max(to, bitmap[row * w + column]);
            }
        }
        stbtt_FreeBitmap(bitmap, nullptr);
        pen += float(advance) * scale;
    }
    // The edge: the strongest letter pixel within `border`, along rows and then along columns.
    const auto widen = [&](const std::vector<uint8_t>& from, int dx, int dy) {
        std::vector<uint8_t> to(from.size(), 0);
        for (int y = 0; y < mask.height; ++y) for (int x = 0; x < mask.width; ++x) {
            uint8_t most = 0;
            for (int step = -border; step <= border; ++step) {
                const int ax = x + step * dx, ay = y + step * dy;
                if (ax >= 0 && ay >= 0 && ax < mask.width && ay < mask.height) most = std::max(most, from[size_t(ay) * size_t(mask.width) + size_t(ax)]);
            }
            to[size_t(y) * size_t(mask.width) + size_t(x)] = most;
        }
        return to;
    };
    mask.edge = widen(widen(mask.letters, 1, 0), 0, 1);
    return mask;
}

uint8_t Mix(uint8_t from, uint8_t to, uint32_t share) { return uint8_t((from * (255 - share) + to * share + 127) / 255); }

void Put(uint8_t* picture, uint32_t width, uint32_t height, const Mask& mask, int left, int top, Colour colour) {
    left &= ~1;
    top &= ~1;
    uint8_t* const colours = picture + size_t(width) * height;
    for (int y = 0; y < mask.height; ++y) for (int x = 0; x < mask.width; ++x) {
        const int px = left + x, py = top + y;
        if (px < 0 || py < 0 || px >= int(width) || py >= int(height)) continue;
        const size_t at = size_t(y) * size_t(mask.width) + size_t(x);
        const uint32_t edge = mask.edge[at], letter = mask.letters[at];
        if (edge == 0) continue;
        uint8_t& light = picture[size_t(py) * width + size_t(px)];
        light = Mix(Mix(light, kDark.y, edge), colour.y, letter);
        if ((px & 1) != 0 || (py & 1) != 0) continue;  // one colour for four pixels
        uint8_t* const uv = colours + size_t(py / 2) * width + size_t(px);
        uv[0] = Mix(Mix(uv[0], kDark.u, edge), colour.u, letter);
        uv[1] = Mix(Mix(uv[1], kDark.v, edge), colour.v, letter);
    }
}

} // namespace

void Draw(uint8_t* picture, uint32_t width, uint32_t height, const Text& text) {
    static const Font font;
    static Mask masks[4];
    if (!font.good) return;
    const auto put = [&](Mask& mask, const std::string& line, float share, float top, Colour colour, float left = -1.0f) {  // left < 0: in the middle
        if (line.empty()) return;
        int size = int(float(height) * share);
        if (mask.text != line || mask.size != size) {
            mask = Make(font, line, size);
            if (mask.width > int(width)) mask = Make(font, line, std::max(size * int(width) / mask.width - 2, 8)), mask.size = size;
        }
        Put(picture, width, height, mask, left < 0 ? (int(width) - mask.width) / 2 : int(float(width) * left), int(float(height) * top), colour);
    };
    put(masks[0], text.line, 0.040f, 0.015f, text.alarm ? kRed : kWhite);
    put(masks[1], text.banner, 0.050f, 0.012f, kYellow);
    const ViewPlace at = PlaceOf(text.view);
    put(masks[2], text.view.line, at.size, at.top, kYellow, at.left);
    put(masks[3], text.view.below, at.belowSize, at.belowTop, kWhite, at.left);
}

} // namespace VideoCaption
