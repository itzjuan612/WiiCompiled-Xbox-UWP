#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// mkw100: Worldwide VR past 9999 (docs/mkw100/netplay.md, "VR past 9999"), the way Retro Rewind
// does it (rr-pulsar PulsarEngine/Network/Rating, GPL-3.0): VR goes up to 1,000,000, kept in a file
// of MKW100's own next to the save (the licence's u16 Rating at +0x9018 keeps min(VR, 9999), so the
// save stays a stock one), and a race's change comes from Retro Rewind's spline in whole VR units.
// Past 12 racers the change is scaled by sqrt(11 / (racers - 1)): a bigger room gives and takes more
// than a 12-racer one, but not in proportion to its size.
//
// The math below is pure (no game memory), so a test can build it alone.
namespace NetplayVr {

constexpr uint32_t kStartVr = 5000;     // a licence that never raced Worldwide, and every CPU
constexpr uint32_t kMinVr = 1;          // as the stock VR (Retro Rewind: 100)
constexpr uint32_t kMaxVr = 1000000;    // Retro Rewind's cap
constexpr uint32_t kLicenceMaxVr = 9999;  // what the licence and the stock pages hold

inline uint32_t Clamp(int64_t vr) {
    return uint32_t(std::clamp<int64_t>(vr, kMinVr, kMaxVr));
}
inline uint16_t LicenceVr(uint32_t vr) {
    return uint16_t(std::clamp<uint32_t>(vr, kMinVr, kLicenceMaxVr));
}

namespace detail {
// Retro Rewind's cubic B-spline over the stock rating curve's control points, in VR units.
inline float Spline(float x) {
    constexpr int16_t kControl[5] = {0, 1, 8, 50, 125};
    float result = 0.0f;
    for (int i = -2; i <= 6; ++i) {
        const int idx = i < 0 ? 0 : (i > 4 ? 4 : i);
        float d = x - float(i);
        if (d < 0.0f) d = -d;
        float w = 0.0f;
        if (d <= 1.0f) {
            w = (4.0f - 6.0f * d * d + 3.0f * d * d * d) / 6.0f;
        } else if (d < 2.0f) {
            const float t = 2.0f - d;
            w = (t * t * t) / 6.0f;
        }
        result += w * float(kControl[idx]);
    }
    return result * (100.0f / 30.0f);
}
constexpr float kBias = 749900.0f;
constexpr float kScale = 0.0000020004f;
inline float Clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Beating an opponent: 1..24, less above 150,000 VR (a tenth at 850,000 and more).
inline float Win(float mine, float theirs) {
    const float sample = Clampf(kBias + (theirs - mine), 0.0f, kBias * 2.0f);
    const float gain = Clampf(Spline(kScale * sample), 1.0f, 24.0f);
    return gain * (0.1f + 0.9f * (1.0f - Clampf((mine - 150000.0f) / 700000.0f, 0.0f, 1.0f)));
}
// Losing to an opponent: 0..-19 (a lower opponent costs more, steeply).
inline float Loss(float mine, float theirs) {
    const float sample = Clampf(kBias - (theirs - mine) * 16.0f, 0.0f, kBias * 2.0f);
    return Clampf(-Spline(kScale * sample), -19.0f, 0.0f);
}
} // namespace detail

// The racer-count scale: 1 up to 12 racers, sqrt(11 / (racers - 1)) past it.
inline float Scale(size_t racers) {
    return racers <= 12 ? 1.0f : std::sqrt(11.0f / float(racers - 1));
}

// The change of racer `me`'s VR in a finished race: vrs and places (1 = first, 0 = no place: counts
// against nobody) of every racer. Every game computes it from the same VRs and places, in the same
// order, so every game gets the same changes.
inline int32_t Change(const std::vector<uint32_t>& vrs, const std::vector<uint32_t>& places, size_t me) {
    using namespace detail;
    const size_t racers = vrs.size();
    if (me >= racers || places.size() != racers || places[me] == 0) return 0;
    const float mine = float(vrs[me]);
    float delta = 0.0f;
    for (size_t j = 0; j < racers; ++j) {
        if (j == me || places[j] == 0 || places[j] == places[me]) continue;
        delta += places[me] < places[j] ? Win(mine, float(vrs[j])) : Loss(mine, float(vrs[j]));
    }
    const float scale = Scale(racers);
    // Retro Rewind: losses shrink below 15,000 VR (a 7.5th at 0).
    if (mine < 15000.0f && delta < 0.0f) {
        const float divider = mine <= 0.0f ? 7.5f : 7.5f - 6.5f * (mine / 15000.0f);
        if (divider > 1.0f) delta /= divider;
    }
    delta *= scale;
    // The most a race takes (Retro Rewind: 50 at 15,000 VR up to 209 from 50,000), grown with the room.
    // Retro Rewind's line goes above 0 below ~4,000 VR (a loser there would gain): MKW100 stops it at 0.
    const float lossCap = std::min(0.0f, (mine >= 50000.0f ? -209.0f : -50.0f - 159.0f * ((mine - 15000.0f) / 35000.0f)) / scale);
    if (delta < lossCap) delta = lossCap;
    if (delta >= -1.01f && delta < 0.0f) delta = 0.0f;
    if (places[me] == 1 && delta < 1.0f) delta = 1.0f;  // the winner always gains (MKW100, since 04.12)
    const float next = Clampf(mine + delta, float(kMinVr), float(kMaxVr));
    return int32_t(next) - int32_t(vrs[me]);  // cut only after the whole race's change
}

// ---- storage (netplay_vr.cpp; game thread) ----
//
// <nand_root>/mkw100/online_vr.txt, one line a licence: "licence=N profile=P vr=V". A licence the file
// has no line for (or one of another profile id: a new licence in that slot) starts at its own
// stock VR, 1:1 (0: 5000).
uint32_t Load(uint32_t licence, uint32_t profileId, uint16_t licenceVr);
void Save(uint32_t licence, uint32_t profileId, uint32_t vr);

} // namespace NetplayVr
