#include "runtime_product.h"

#include <cstdint>

namespace RuntimeProduct {

const Descriptor& Active() noexcept {
    static constexpr Descriptor descriptor{
        Kind::BaseGame,
        "WiiCompiled",
    };
    return descriptor;
}

} // namespace RuntimeProduct

// mkw100: the base game has no Retro Rewind code (guest_abi/rr_versions.h). The RetroRewind
// product gets its value from translate-mod's mkw100_rr_build.cpp.
extern "C" const uint8_t kMkwRetroRewindBuild = 0;
