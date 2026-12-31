// mkw100: position icons for 13th and up, drawn at run time from digit glyphs.
//
// The inputs are ten digits and four suffixes as 4x ink masks (rank_glyphs.bin, "MKRG" v1; see
// runtime/assets/rank_icons/README.md). This file lays them out at 4x the game's 180x128:
//   - digits on one baseline at their advances, the suffix after a gap, both narrowed to fit
//     (or widened up to 1.3x);
//   - outline = 27x27 max filter, rim = 9x9; a dark 3D edge = the outline shifted three times, blurred;
//   - a vertical gradient fill whose colours depend on the place and the racer count (PaletteFor);
//   - straight-alpha "over" composites; one premultiplied Lanczos-3 down to 1x; RGB5A3 TPL.

#include "rank_compose.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>

namespace rank_compose {

constexpr int kW = 180, kH = 128, kS = 4;
constexpr int kCw = kW * kS, kCh = kH * kS;
constexpr int kDigitH = 104 * kS, kSuffixH = 40 * kS, kBaseline = 113 * kS;
constexpr int kGap = 2 * kS, kAvail = 158 * kS;
// With the racer count under the place: both rows' heights and baselines.
constexpr int kPlaceH = 74 * kS, kPlaceBaseline = 79 * kS, kTotalH = 27 * kS, kTotalBaseline = 117 * kS;

struct Rgb { float r, g, b; };
struct Palette { Rgb top, mid, bottom, edge, rim; };
constexpr Palette kGold{{255, 252, 208}, {255, 212, 48}, {234, 128, 14}, {40, 20, 4}, {255, 246, 196}};
constexpr Palette kSilver{{255, 255, 255}, {204, 212, 222}, {112, 124, 142}, {18, 22, 30}, {250, 252, 255}};
constexpr Palette kBronze{{255, 230, 200}, {214, 134, 74}, {124, 60, 24}, {32, 14, 6}, {255, 224, 192}};
constexpr Palette kBlue{{229, 255, 252}, {69, 218, 226}, {44, 115, 204}, {6, 14, 38}, {210, 246, 255}};
constexpr Palette kGreen{{236, 255, 214}, {112, 232, 92}, {36, 150, 52}, {8, 30, 10}, {220, 255, 200}};
constexpr Palette kRed{{255, 222, 214}, {248, 72, 62}, {160, 12, 30}, {38, 4, 8}, {255, 208, 202}};

// The first tenth of the field is gold (as the game's own 4th to 12th), the second silver, the third
// bronze; then green to the middle, blue to 80 percent and red to the end.
const Palette& PaletteFor(uint32_t place, uint32_t racers) {
    const uint64_t tenths = uint64_t(place) * 10, n = racers;
    if (tenths <= n) return kGold;
    if (tenths <= 2 * n) return kSilver;
    if (tenths <= 3 * n) return kBronze;
    if (tenths <= 5 * n) return kGreen;
    if (tenths <= 8 * n) return kBlue;
    return kRed;
}

struct Mask {
    int w = 0, h = 0;
    std::vector<float> v;  // coverage 0..255
    Mask() = default;
    Mask(int width, int height) : w(width), h(height), v(size_t(width) * height, 0.0f) {}
    float& at(int x, int y) { return v[size_t(y) * w + x]; }
    float at(int x, int y) const { return v[size_t(y) * w + x]; }
};

struct Glyph {
    int left = 0, top = 0;   // ink box from the pen on the baseline
    double advance = 0;
    Mask ink;
};

std::array<Glyph, 10> g_digits;
std::array<Glyph, 4> g_suffixes;  // st, nd, rd, th
bool g_loaded = false;

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

// Crops a mask to its nonzero pixels (Pillow's getbbox), keeping the offset.
Mask Crop(const Mask& m, int& dx, int& dy) {
    int x0 = m.w, y0 = m.h, x1 = -1, y1 = -1;
    for (int y = 0; y < m.h; ++y)
        for (int x = 0; x < m.w; ++x)
            if (m.at(x, y) > 0) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
    dx = dy = 0;
    if (x1 < 0) return Mask(1, 1);
    Mask out(x1 - x0 + 1, y1 - y0 + 1);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) out.at(x - x0, y - y0) = m.at(x, y);
    dx = x0; dy = y0;
    return out;
}

// Pillow's resampling filters.
double Bicubic(double x) {
    constexpr double a = -0.5;
    x = std::fabs(x);
    if (x < 1.0) return ((a + 2.0) * x - (a + 3.0)) * x * x + 1.0;
    if (x < 2.0) return (((x - 5.0) * x + 8.0) * x - 4.0) * a;
    return 0.0;
}
double Sinc(double x) {
    if (x == 0.0) return 1.0;
    x *= 3.14159265358979323846;
    return std::sin(x) / x;
}
double Lanczos(double x) { return (x > -3.0 && x < 3.0) ? Sinc(x) * Sinc(x / 3.0) : 0.0; }

// Pillow's ImagingResample coefficients for one axis: `in` samples to `out`.
struct Taps { int first; std::vector<double> w; };
std::vector<Taps> Coefficients(int in, int out, double (*filter)(double), double support) {
    const double scale = double(in) / out;
    const double filterscale = std::max(scale, 1.0);
    const double reach = support * filterscale;
    std::vector<Taps> taps(out);
    for (int i = 0; i < out; ++i) {
        const double center = (i + 0.5) * scale;
        const int xmin = std::max(int(center - reach + 0.5), 0);
        const int xmax = std::min(int(center + reach + 0.5), in);
        double total = 0;
        taps[i].first = xmin;
        for (int x = xmin; x < xmax; ++x) {
            const double w = filter((x - center + 0.5) / filterscale);
            taps[i].w.push_back(w);
            total += w;
        }
        if (total != 0)
            for (double& w : taps[i].w) w /= total;
    }
    return taps;
}

Mask ResizeHeight(const Mask& m, int height) {
    if (height == m.h) return m;
    const auto taps = Coefficients(m.h, height, Bicubic, 2.0);
    Mask out(m.w, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < m.w; ++x) {
            double s = 0;
            for (size_t k = 0; k < taps[y].w.size(); ++k) s += taps[y].w[k] * m.at(x, taps[y].first + int(k));
            out.at(x, y) = float(std::clamp(s, 0.0, 255.0));
        }
    return out;
}

Mask ResizeWidth(const Mask& m, int width) {
    if (width == m.w) return m;
    const auto taps = Coefficients(m.w, width, Bicubic, 2.0);
    Mask out(width, m.h);
    for (int y = 0; y < m.h; ++y)
        for (int x = 0; x < width; ++x) {
            double s = 0;
            for (size_t k = 0; k < taps[x].w.size(); ++k) s += taps[x].w[k] * m.at(taps[x].first + int(k), y);
            out.at(x, y) = float(std::clamp(s, 0.0, 255.0));
        }
    return out;
}

// The filters go through whole rows for each step, which the compiler turns into a few pixels at a time.
// Pillow's MaxFilter(2r+1): the square neighbourhood's maximum, row and column on their own. The maximum of n pixels from x on is that
// of the first half and of the second one, so a width of 27 takes five steps. Outside the mask is 0.
Mask Grow(const Mask& m, int r) {
    const int n = 2 * r + 1, w = m.w, h = m.h;
    Mask row(w, h), out(w, h);
    std::vector<float> line(size_t(w) + 2 * n);
    for (int y = 0; y < h; ++y) {
        std::fill(line.begin(), line.end(), 0.0f);
        std::copy_n(&m.v[size_t(y) * w], w, line.begin() + r);  // line[x + r] is pixel x: from line[x] on, n pixels are its neighbourhood
        for (int have = 1; have < n;) {
            const int more = std::min(have, n - have);
            float* const to = line.data();
            for (int x = 0, end = w + 2 * n - more; x < end; ++x) to[x] = std::max(to[x], to[x + more]);
            have += more;
        }
        std::copy_n(line.begin(), w, &row.v[size_t(y) * w]);
    }
    // The same with whole rows. rows[y + r] is row y.
    std::vector<float> rows(size_t(h + 2 * n) * w);
    std::copy(row.v.begin(), row.v.end(), rows.begin() + size_t(r) * w);
    for (int have = 1; have < n;) {
        const int more = std::min(have, n - have);
        for (int y = 0; y < h + 2 * n - more; ++y) {
            float* const to = &rows[size_t(y) * w];
            const float* const from = to + size_t(more) * w;
            for (int x = 0; x < w; ++x) to[x] = std::max(to[x], from[x]);
        }
        have += more;
    }
    std::copy_n(rows.begin(), out.v.size(), out.v.begin());
    return out;
}

// `m` moved by (dx, dy), both 0 or more, laid into `to` where it is stronger.
void LayShifted(Mask& to, const Mask& m, int dx, int dy) {
    for (int y = 0; y + dy < m.h; ++y) {
        const float* const from = &m.v[size_t(y) * m.w];
        float* const at = &to.v[size_t(y + dy) * m.w + dx];
        for (int x = 0, end = m.w - dx; x < end; ++x) at[x] = std::max(at[x], from[x]);
    }
}

// The rows of a mask with anything in them: first, and one past the last.
std::array<int, 2> Rows(const Mask& m) {
    const auto empty = [&m](int y) {
        const float* const row = &m.v[size_t(y) * m.w];
        return std::all_of(row, row + m.w, [](float v) { return v <= 0; });
    };
    int first = 0, last = m.h;
    while (first < last && empty(first)) ++first;
    while (last > first && empty(last - 1)) --last;
    return {first, last};
}

Mask Blur(const Mask& m, double sigma) {
    const int r = int(std::ceil(sigma * 3.0));
    std::vector<float> k(2 * r + 1);
    double total = 0;
    for (int i = -r; i <= r; ++i) total += k[i + r] = float(std::exp(-(i * i) / (2.0 * sigma * sigma)));
    for (float& w : k) w = float(w / total);
    Mask row(m.w, m.h), out(m.w, m.h);
    std::vector<float> wide(size_t(m.w) + 2 * r);  // a row with its ends repeated
    for (int y = 0; y < m.h; ++y) {
        const float* const from = &m.v[size_t(y) * m.w];
        for (int x = 0; x < int(wide.size()); ++x) wide[x] = from[std::clamp(x - r, 0, m.w - 1)];
        float* const to = &row.v[size_t(y) * m.w];
        for (int i = 0; i <= 2 * r; ++i)
            for (int x = 0; x < m.w; ++x) to[x] += k[i] * wide[x + i];
    }
    for (int y = 0; y < m.h; ++y) {
        float* const to = &out.v[size_t(y) * m.w];
        for (int i = -r; i <= r; ++i) {
            const float* const from = &row.v[size_t(std::clamp(y + i, 0, m.h - 1)) * m.w];
            for (int x = 0; x < m.w; ++x) to[x] += k[i + r] * from[x];
        }
    }
    return out;
}

// An RGBA canvas, 0..255 floats. While it is painted on, the colours are multiplied by the coverage: a layer over another then takes no
// division, and the way down to 1x needs them like that. Paint's result has them straight again.
struct Canvas {
    int w, h;
    std::vector<float> r, g, b, a;
    Canvas(int width, int height)
        : w(width), h(height), r(size_t(width) * height), g(r.size()), b(r.size()), a(r.size()) {}
    // One row of a layer in one colour over what is there (source over), its coverage 0..255.
    void OverRow(int y, const Rgb& c, const float* cover) {
        const size_t at = size_t(y) * w;
        float* const pr = &r[at]; float* const pg = &g[at]; float* const pb = &b[at]; float* const pa = &a[at];
        for (int x = 0; x < w; ++x) {
            const float as = cover[x] * (1.0f / 255.0f), under = 1.0f - as;
            pr[x] = c.r * as + pr[x] * under;
            pg[x] = c.g * as + pg[x] * under;
            pb[x] = c.b * as + pb[x] * under;
            pa[x] = cover[x] + pa[x] * under;
        }
    }
    void Solid(const Rgb& c, const Mask& m, float scale = 1.0f) {
        std::vector<float> cover(w);
        const auto [first, last] = Rows(m);
        for (int y = first; y < last; ++y) {
            const float* const from = &m.v[size_t(y) * w];
            for (int x = 0; x < w; ++x) cover[x] = float(int(from[x] * scale + 0.5f));
            OverRow(y, c, cover.data());
        }
    }
    // Top to mid over the first half of y0..y1, mid to bottom over the rest.
    void Gradient(const Palette& p, const Mask& m, int y0, int y1) {
        const auto [first, last] = Rows(m);
        for (int y = first; y < last; ++y) {
            const double t = std::clamp(double(y - y0) / std::max(1, y1 - y0), 0.0, 1.0);
            const Rgb& from = t < 0.5 ? p.top : p.mid;
            const Rgb& to = t < 0.5 ? p.mid : p.bottom;
            const double u = t < 0.5 ? t / 0.5 : (t - 0.5) / 0.5;
            const Rgb c{float(std::round(from.r * (1 - u) + to.r * u)), float(std::round(from.g * (1 - u) + to.g * u)),
                        float(std::round(from.b * (1 - u) + to.b * u))};
            OverRow(y, c, &m.v[size_t(y) * w]);
        }
    }
};

const char* Ordinal(uint32_t n) {
    if (n % 100 >= 11 && n % 100 <= 13) return "th";
    switch (n % 10) {
        case 1: return "st";
        case 2: return "nd";
        case 3: return "rd";
        default: return "th";
    }
}

// The number's ink mask, cropped.
Mask NumberMask(uint32_t place) {
    const std::string text = std::to_string(place);
    double pen = 0;
    int x0 = 1 << 30, x1 = -(1 << 30), y0 = 1 << 30, y1 = -(1 << 30);
    std::vector<int> at;
    for (char c : text) {
        const Glyph& g = g_digits[c - '0'];
        const int x = int(std::lround(pen)) + g.left;
        at.push_back(x);
        x0 = std::min(x0, x); x1 = std::max(x1, x + g.ink.w);
        y0 = std::min(y0, g.top); y1 = std::max(y1, g.top + g.ink.h);
        pen += g.advance;
    }
    Mask m(x1 - x0, y1 - y0);
    for (size_t i = 0; i < text.size(); ++i) {
        const Glyph& g = g_digits[text[i] - '0'];
        for (int y = 0; y < g.ink.h; ++y)
            for (int x = 0; x < g.ink.w; ++x) {
                float& d = m.at(at[i] - x0 + x, g.top - y0 + y);
                d = std::max(d, g.ink.at(x, y));
            }
    }
    int dx, dy;
    return Crop(m, dx, dy);
}

const Glyph& Suffix(uint32_t place) {
    const char* s = Ordinal(place);
    static constexpr const char* kNames[4] = {"st", "nd", "rd", "th"};
    for (int i = 0; i < 4; ++i)
        if (std::strcmp(kNames[i], s) == 0) return g_suffixes[i];
    return g_suffixes[3];
}

// One part of the picture: its ink on the 4x canvas and the rows its gradient runs over.
struct Ink { Mask mask; int top, bottom; };

void Paste(Mask& to, const Mask& from, int ox, int oy) {
    for (int y = 0; y < from.h; ++y)
        for (int x = 0; x < from.w; ++x)
            if (ox + x >= 0 && ox + x < to.w && oy + y >= 0 && oy + y < to.h)
                to.at(ox + x, oy + y) = std::max(to.at(ox + x, oy + y), from.at(x, y));
}

Canvas Paint(const Palette& p, const std::vector<Ink>& inks);

// The place in a smaller row, with "/<total>" under it.
Canvas RenderWithTotal(uint32_t place, uint32_t total) {
    const Palette& p = PaletteFor(place, total);
    const auto scaled = [](const Mask& m, double sx, double sy) {
        return ResizeWidth(ResizeHeight(m, std::max(1, int(std::lround(m.h * sy)))), std::max(1, int(std::lround(m.w * sx))));
    };
    const Mask num = NumberMask(place), suf = Suffix(place).ink, tot = NumberMask(total);
    const double s = double(kPlaceH) / kDigitH, t = double(kTotalH) / kDigitH;
    const double fit = std::min(1.0, (kAvail - kGap) / (s * (num.w + suf.w)));  // narrower when it is too wide
    const Mask num1 = scaled(num, s * fit, s), suf1 = scaled(suf, s * fit, s), tot1 = scaled(tot, t, t);
    // The slash: a bar leaning like the digits.
    const int bar = 5 * kS, slashW = 13 * kS;
    Mask slash(slashW, tot1.h);
    for (int y = 0; y < slash.h; ++y) {
        const double centre = slashW - bar / 2.0 - double(y) / std::max(1, slash.h - 1) * (slashW - bar);
        for (int x = 0; x < slashW; ++x)
            slash.at(x, y) = float(255.0 * std::clamp(bar / 2.0 + 0.5 - std::fabs(x + 0.5 - centre), 0.0, 1.0));
    }
    const int width = num1.w + kGap + suf1.w, totalWidth = slash.w + kGap + tot1.w;
    const int left = (kCw - std::max(width, totalWidth)) / 2 - 3 * kS, right = left + std::max(width, totalWidth);
    Mask mnum(kCw, kCh), msuf(kCw, kCh), mtot(kCw, kCh);
    Paste(mnum, num1, right - width, kPlaceBaseline - num1.h);
    Paste(msuf, suf1, right - suf1.w, kPlaceBaseline - suf1.h);
    Paste(mtot, slash, right - totalWidth, kTotalBaseline - slash.h);
    Paste(mtot, tot1, right - tot1.w, kTotalBaseline - tot1.h);
    return Paint(p, {{mnum, kPlaceBaseline - kPlaceH, kPlaceBaseline},
                     {msuf, kPlaceBaseline - int(kSuffixH * s), kPlaceBaseline},
                     {mtot, kTotalBaseline - kTotalH, kTotalBaseline}});
}

// The place alone, at 1x, straight alpha.
Canvas Render(uint32_t place, uint32_t racers) {
    const Palette& p = PaletteFor(place, racers);
    Mask num = NumberMask(place);
    Mask suf = Suffix(place).ink;
    int width = num.w + kGap + suf.w;
    if (width > kAvail || width < kAvail * 0.92) {
        const double k = std::min(1.3, (kAvail * (width < kAvail ? 0.96 : 1.0) - kGap) / double(num.w + suf.w));
        num = ResizeWidth(num, std::max(1, int(std::lround(num.w * k))));
        suf = ResizeWidth(suf, std::max(1, int(std::lround(suf.w * k))));
        width = num.w + kGap + suf.w;
    }
    const int x0 = (kCw - width) / 2 - 3 * kS;
    Mask mnum(kCw, kCh), msuf(kCw, kCh);
    Paste(mnum, num, x0, kBaseline - num.h);
    Paste(msuf, suf, x0 + num.w + kGap, kBaseline - suf.h);
    return Paint(p, {{mnum, kBaseline - kDigitH, kBaseline}, {msuf, kBaseline - kSuffixH, kBaseline}});
}

// Outline, 3D edge, rim and gradient fill round the ink, then down to 1x.
Canvas Paint(const Palette& p, const std::vector<Ink>& inks) {
    Mask full = inks[0].mask;
    for (size_t i = 1; i < inks.size(); ++i) LayShifted(full, inks[i].mask, 0, 0);
    const Mask outline = Grow(full, 13);  // round(3.2 * 4)
    Mask extrude(kCw, kCh);
    LayShifted(extrude, outline, 2 * kS, 3 * kS);
    LayShifted(extrude, outline, 3 * kS, 4 * kS);
    LayShifted(extrude, outline, 4 * kS, 6 * kS);
    extrude = Blur(extrude, 0.4 * kS);
    const Mask rim = Grow(full, 4);  // round(1.0 * 4)

    Canvas c(kCw, kCh);
    c.Solid({0, 0, 0}, extrude, 0.85f);
    c.Solid(p.edge, outline);
    c.Solid(p.rim, rim);
    for (const Ink& ink : inks) c.Gradient(p, Blur(ink.mask, 0.25 * kS), ink.top, ink.bottom);

    // Lanczos down to 1x, the rows first: a quarter of the picture is left for the columns, which take one pixel at a time.
    static const auto tx = Coefficients(kCw, kW, Lanczos, 3.0);
    static const auto ty = Coefficients(kCh, kH, Lanczos, 3.0);
    const std::array<const std::vector<float>*, 4> planes{&c.r, &c.g, &c.b, &c.a};
    Canvas out(kW, kH);
    const std::array<std::vector<float>*, 4> outPlanes{&out.r, &out.g, &out.b, &out.a};
    std::vector<float> row(kCw);
    for (int ch = 0; ch < 4; ++ch) {
        for (int y = 0; y < kH; ++y) {
            std::fill(row.begin(), row.end(), 0.0f);
            for (size_t k = 0; k < ty[y].w.size(); ++k) {
                const float* const from = &(*planes[ch])[size_t(ty[y].first + int(k)) * kCw];
                const float w = float(ty[y].w[k]);
                float* const to = row.data();
                for (int x = 0; x < kCw; ++x) to[x] += w * from[x];
            }
            float* const dst = &(*outPlanes[ch])[size_t(y) * kW];
            for (int x = 0; x < kW; ++x) {
                double s = 0;
                const float* const at = &row[tx[x].first];
                for (size_t k = 0; k < tx[x].w.size(); ++k) s += tx[x].w[k] * at[k];
                dst[x] = float(std::clamp(s, 0.0, 255.0));
            }
        }
    }
    for (size_t i = 0; i < out.a.size(); ++i) {
        const float alpha = std::round(out.a[i]);
        out.a[i] = alpha;
        if (alpha <= 0) { out.r[i] = out.g[i] = out.b[i] = 0; continue; }
        out.r[i] = std::clamp(out.r[i] * 255.0f / alpha, 0.0f, 255.0f);
        out.g[i] = std::clamp(out.g[i] * 255.0f / alpha, 0.0f, 255.0f);
        out.b[i] = std::clamp(out.b[i] * 255.0f / alpha, 0.0f, 255.0f);
    }
    return out;
}

uint16_t Rgb5a3(int r, int g, int b, int a) {
    if (a >= 0xE0) return uint16_t(0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3));
    return uint16_t((a >> 5) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4));
}

void Put32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    v[at] = uint8_t(x >> 24); v[at + 1] = uint8_t(x >> 16); v[at + 2] = uint8_t(x >> 8); v[at + 3] = uint8_t(x);
}

} // namespace rank_compose

namespace RankCompose {

bool LoadGlyphs(const std::vector<uint8_t>& file) {
    namespace rc = rank_compose;
    rc::g_loaded = false;
    if (file.size() < 8 || std::memcmp(file.data(), "MKRG", 4) != 0 || rc::Be16(&file[4]) != 1) return false;
    const uint16_t count = rc::Be16(&file[6]);
    size_t at = 8;
    int digits = 0, suffixes = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (at + 16 > file.size()) return false;
        const char name[3] = {char(file[at]), char(file[at + 1]), 0};
        rc::Glyph g;
        g.left = int16_t(rc::Be16(&file[at + 2]));
        g.top = int16_t(rc::Be16(&file[at + 4]));
        g.advance = rc::Be32(&file[at + 6]) / 65536.0;
        const int w = rc::Be16(&file[at + 10]), h = rc::Be16(&file[at + 12]);
        at += 14;
        if (w <= 0 || h <= 0 || at + size_t(w) * h > file.size()) return false;
        rc::Mask raw(w, h);
        for (size_t k = 0; k < raw.v.size(); ++k) raw.v[k] = file[at + k];
        at += size_t(w) * h;
        int dx, dy;
        g.ink = rc::Crop(raw, dx, dy);
        g.left += dx;
        g.top += dy;
        if (name[0] >= '0' && name[0] <= '9' && name[1] == ' ') {
            rc::g_digits[name[0] - '0'] = std::move(g);
            ++digits;
        } else {
            static constexpr const char* kNames[4] = {"st", "nd", "rd", "th"};
            for (int s = 0; s < 4; ++s)
                if (std::strcmp(kNames[s], name) == 0) { rc::g_suffixes[s] = std::move(g); ++suffixes; }
        }
    }
    rc::g_loaded = digits == 10 && suffixes == 4;
    return rc::g_loaded;
}

bool Loaded() { return rank_compose::g_loaded; }

std::vector<uint8_t> Rgba(uint32_t place, uint32_t racers, bool showRacers) {
    namespace rc = rank_compose;
    if (!rc::g_loaded || place == 0) return {};
    const rc::Canvas c = showRacers ? rc::RenderWithTotal(place, racers) : rc::Render(place, racers);
    std::vector<uint8_t> out(size_t(rc::kW) * rc::kH * 4);
    for (size_t i = 0; i < c.a.size(); ++i) {
        out[4 * i] = uint8_t(std::lround(c.r[i]));
        out[4 * i + 1] = uint8_t(std::lround(c.g[i]));
        out[4 * i + 2] = uint8_t(std::lround(c.b[i]));
        out[4 * i + 3] = uint8_t(std::lround(c.a[i]));
    }
    return out;
}

std::vector<uint8_t> Tpl(uint32_t place, uint32_t racers, bool showRacers) {
    namespace rc = rank_compose;
    const std::vector<uint8_t> px = Rgba(place, racers, showRacers);
    if (px.empty()) return {};
    // The game's header layout, image data at 0x40 in 4x4 blocks.
    std::vector<uint8_t> tpl(0x40 + size_t(rc::kW) * rc::kH * 2, 0);
    rc::Put32(tpl, 0x00, 0x0020AF30);
    rc::Put32(tpl, 0x04, 1);
    rc::Put32(tpl, 0x08, 0x0C);
    rc::Put32(tpl, 0x0C, 0x14);
    tpl[0x14] = uint8_t(rc::kH >> 8); tpl[0x15] = uint8_t(rc::kH);
    tpl[0x16] = uint8_t(rc::kW >> 8); tpl[0x17] = uint8_t(rc::kW);
    rc::Put32(tpl, 0x18, 5);
    rc::Put32(tpl, 0x1C, 0x40);
    rc::Put32(tpl, 0x28, 1);
    rc::Put32(tpl, 0x2C, 1);
    size_t at = 0x40;
    for (int by = 0; by < rc::kH; by += 4)
        for (int bx = 0; bx < rc::kW; bx += 4)
            for (int y = by; y < by + 4; ++y)
                for (int x = bx; x < bx + 4; ++x) {
                    uint16_t v = 0;
                    if (x < rc::kW && y < rc::kH) {
                        const uint8_t* p = &px[(size_t(y) * rc::kW + x) * 4];
                        v = rc::Rgb5a3(p[0], p[1], p[2], p[3]);
                    }
                    tpl[at++] = uint8_t(v >> 8);
                    tpl[at++] = uint8_t(v);
                }
    return tpl;
}

} // namespace RankCompose

#ifdef RANK_COMPOSE_TEST
// Standalone check: rank_compose_test <rank_glyphs.bin> <out dir> <place>-<racers> | <place>/<racers> ...
// writes rank<place>of<racers>.rgba and .tpl; with "/" the racer count is drawn under the place (rank...n).
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!RankCompose::LoadGlyphs(bytes)) { std::puts("bad glyph file"); return 1; }
    for (int i = 3; i < argc; ++i) {
        char* end = nullptr;
        const uint32_t place = uint32_t(std::strtoul(argv[i], &end, 10));
        if (*end != '-' && *end != '/') return 2;
        const bool show = *end == '/';
        const uint32_t racers = uint32_t(std::strtoul(end + 1, nullptr, 10));
        const std::string name = std::string(argv[2]) + "/rank" + std::to_string(place) + "of" + std::to_string(racers) + (show ? "n" : "");
        const auto rgba = RankCompose::Rgba(place, racers, show);
        std::ofstream(name + ".rgba", std::ios::binary).write(reinterpret_cast<const char*>(rgba.data()), std::streamsize(rgba.size()));
        const auto tpl = RankCompose::Tpl(place, racers, show);
        std::ofstream(name + ".tpl", std::ios::binary).write(reinterpret_cast<const char*>(tpl.data()), std::streamsize(tpl.size()));
    }
    std::puts("ok");
    return 0;
}
#endif
