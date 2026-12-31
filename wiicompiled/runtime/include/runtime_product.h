#pragma once

#include <span>
#include <string_view>

namespace RecompMod { bool HasGeckoCodes(); }

namespace RuntimeProduct {

enum class Kind {
    BaseGame,
    RetroRewind,
};

struct Descriptor {
    Kind kind;
    std::string_view displayName;
};

// Each public executable links exactly one small provider definition. Keeping
// this selection out of target-wide preprocessor definitions lets the native
// runtime be compiled once and shared by every product.
const Descriptor& Active() noexcept;

#if defined(__linux__)
std::span<const unsigned char> IconPng() noexcept;
#endif

// The mod product, whatever its pack. mkw100: with only the player's own Gecko codes built in it is the
// base game in every other way (docs/mkw100/gecko-codes.md), so it counts as that.
inline bool IsRetroRewind() noexcept {
    return Active().kind == Kind::RetroRewind && !RecompMod::HasGeckoCodes();
}

} // namespace RuntimeProduct
