#pragma once

// mkw100: Retro Rewind builds and their address map (rr_versions.inc says how it is used).
//
//   RrVersions::Current()   the Retro Rewind build this exe was translated from (None: no RR code)
//   RrVersions::Map(a)      a Retro Rewind 6.13.5 address in the running build
//
// GuestRegion::Translate and MKW_GADDR call Map for addresses in the Retro Rewind module, so
// REGISTER_NATIVE_* and MKW_GUEST_NEXT keep naming 6.13.5 addresses.

#include <cstddef>
#include <cstdint>

// Written by translate-mod into the mod's generated sources (0 when the mod is not Retro Rewind);
// base_product.cpp gives the base game's 0.
extern "C" const uint8_t kMkwRetroRewindBuild;

namespace RrVersions {

enum class Build : uint8_t {
    None = 0,
    V6135 = 1,  // Retro Rewind 6.13.5: the addresses MKW100's sources name
    V6140 = 2,  // Retro Rewind 6.14.0
    V6143 = 3,  // Retro Rewind 6.14.3 (6.14.0's layouts, its code moved)
};

struct BuildInfo {
    Build id;
    uint8_t sha1[20];
    uint32_t internalVersion;  // Pulsar's kmWrite32(0x800017D4, ...)
    const char* name;
};

namespace detail {
constexpr uint8_t Hex(char c) {
    return static_cast<uint8_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
}
constexpr BuildInfo Make(Build id, const char (&hex)[41], uint32_t internalVersion, const char* name) {
    BuildInfo b{id, {}, internalVersion, name};
    for (size_t i = 0; i < 20; ++i) b.sha1[i] = static_cast<uint8_t>(Hex(hex[2 * i]) << 4 | Hex(hex[2 * i + 1]));
    return b;
}
struct Pair {
    uint32_t v6135;
    uint32_t moved[2];  // in 6.14.0, 6.14.3 (Build id 2, 3)
};
}  // namespace detail

inline constexpr BuildInfo kBuilds[] = {
#define MKW_RR_BUILD(id, sha1, internalVersion, name) detail::Make(Build(id), #sha1, internalVersion, name),
#define MKW_RR_ADDR(a, b, c)
#include "guest_abi/rr_versions.inc"
#undef MKW_RR_ADDR
#undef MKW_RR_BUILD
};

inline constexpr detail::Pair kPairs[] = {
#define MKW_RR_BUILD(id, sha1, internalVersion, name)
#define MKW_RR_ADDR(a, b, c) {0x##a##u, {0x##b##u, 0x##c##u}},
#include "guest_abi/rr_versions.inc"
#undef MKW_RR_ADDR
#undef MKW_RR_BUILD
};

// Retro Rewind 6.13.5's module: code and bss (0x77944 + 0x38158 bytes at 0x81800000). Addresses
// past it (the RR + Item Fever marker, Item Fever's code at 0x818C0000) never move.
inline constexpr uint32_t kModuleFirst = 0x81800000u;
inline constexpr uint32_t kModuleEnd = 0x818AFA9Cu;
constexpr bool InModule(uint32_t a) { return a >= kModuleFirst && a < kModuleEnd; }

constexpr bool PairsAreValid() {
    for (size_t i = 0; i < sizeof(kPairs) / sizeof(kPairs[0]); ++i) {
        if (!InModule(kPairs[i].v6135)) return false;
        for (size_t j = 0; j < i; ++j)
            if (kPairs[j].v6135 == kPairs[i].v6135 || kPairs[j].moved[0] == kPairs[i].moved[0] ||
                kPairs[j].moved[1] == kPairs[i].moved[1])
                return false;
    }
    return true;
}
static_assert(PairsAreValid(), "rr_versions.inc: an address outside Retro Rewind's module, or listed twice");

inline Build Current() noexcept { return static_cast<Build>(kMkwRetroRewindBuild); }

constexpr uint32_t MapTo(uint32_t a, Build build) {
    if ((build != Build::V6140 && build != Build::V6143) || !InModule(a)) return a;
    for (const detail::Pair& p : kPairs)
        if (p.v6135 == a) return p.moved[static_cast<uint8_t>(build) - 2];
    return a;
}

inline uint32_t Map(uint32_t a) noexcept { return MapTo(a, Current()); }

// 6.14.0 and later: the class layouts 6.14.0 changed (KO::Mgr, Pulsar::System, Outfit C), kept since.
inline bool Is614Layout() noexcept { return Current() == Build::V6140 || Current() == Build::V6143; }

// The build whose Kamek code digest this is, or None.
inline Build FromDigest(const uint8_t* sha1) noexcept {
    for (const BuildInfo& b : kBuilds) {
        bool same = true;
        for (size_t i = 0; i < 20; ++i) same &= sha1[i] == b.sha1[i];
        if (same) return b.id;
    }
    return Build::None;
}

inline const char* Name(Build build) noexcept {
    for (const BuildInfo& b : kBuilds)
        if (b.id == build) return b.name;
    return "no Retro Rewind";
}

}  // namespace RrVersions
