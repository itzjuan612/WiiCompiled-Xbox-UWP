// The cold leaf helpers of ppc_isa_float.h promise to keep every vector register (preserve_all), so with AVX their callers
// leave eight game registers in one YMM register across the call. Clang ended such a helper with VZEROUPPER: the upper four
// came back as zero, and the game jumped to address 0 a little later.
#include "isa/ppc_isa_float.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {

using Eight = uint32_t __attribute__((vector_size(32)));

int g_failures = 0;
volatile double g_result;
volatile float g_nan = std::numeric_limits<float>::quiet_NaN();
volatile float g_one = 1.0f;
volatile double g_tiny = 0x1p-140;

template <typename Call>
__attribute__((noinline)) void KeepsRegisters(const char* name, Call call) {
    uint32_t before[4][8], after[4][8];
    for (uint32_t i = 0; i < 32; ++i) before[i / 8][i % 8] = 0x91000001u + i;
    Eight a, b, c, d;
    std::memcpy(&a, before[0], 32);
    std::memcpy(&b, before[1], 32);
    std::memcpy(&c, before[2], 32);
    std::memcpy(&d, before[3], 32);
    asm volatile("" : "+x"(a), "+x"(b), "+x"(c), "+x"(d));
    g_result = call();
    asm volatile("" : "+x"(a), "+x"(b), "+x"(c), "+x"(d));
    std::memcpy(after[0], &a, 32);
    std::memcpy(after[1], &b, 32);
    std::memcpy(after[2], &c, 32);
    std::memcpy(after[3], &d, 32);
    if (std::memcmp(before, after, sizeof(before)) != 0) {
        std::fprintf(stderr, "%s lost part of its caller's vector registers\n", name);
        ++g_failures;
    }
}

} // namespace

int main() {
    const auto add = [](auto x, auto y) { return x + y; };
    const auto sub = [](auto x, auto y) { return x - y; };
    const auto mul = [](auto x, auto y) { return x * y; };
    const auto div = [](auto x, auto y) { return x / y; };
    KeepsRegisters("PpcForceSingleValueSlowInline", [] { return PpcForceSingleValueSlowInline(g_tiny); });
    KeepsRegisters("PpcFlushSubnormalForNi", [] { return PpcFlushSubnormalForNi(static_cast<float>(g_tiny)); });
    KeepsRegisters("PpcRoundSubnormal25Bit", [] { return PpcRoundSubnormal25Bit(PpcBitCastToU64Inline(g_tiny * 0x1p-900)); });
    KeepsRegisters("PpcMaddNanResult", [] { return PpcMaddNanResult(g_nan, g_one, g_one, g_nan); });
    KeepsRegisters("PpcWidenExceptionalSingle", [] { return PpcWidenExceptionalSingle(PpcBitCastToU32Inline(g_nan)); });
    KeepsRegisters("PpcNativeSingleSlow add", [&] { return PpcNativeSingleSlow(PpcLoadedSingle{g_nan}, PpcLoadedSingle{g_one}, add); });
    KeepsRegisters("PpcNativeSingleSlow sub", [&] { return PpcNativeSingleSlow(PpcLoadedSingle{g_one}, PpcLoadedSingle{g_nan}, sub); });
    KeepsRegisters("PpcNativeSingleSlow mul", [&] { return PpcNativeSingleSlow(float{g_one}, PpcLoadedSingle{g_one}, mul); });
    KeepsRegisters("PpcNativeSingleSlow div", [&] { return PpcNativeSingleSlow(float{g_one}, float{g_one}, div); });
    KeepsRegisters("PpcFsubsSingleInline", [] { return PpcFsubsSingleInline(PpcLoadedSingle{g_nan}, PpcLoadedSingle{g_one}); });
    KeepsRegisters("PpcFmulsSingleInline", [] { return PpcFmulsSingleInline(PpcLoadedSingle{g_nan}, PpcLoadedSingle{g_one}); });
    if (g_failures == 0) std::puts("cold leaf tests passed");
    return g_failures == 0 ? 0 : 1;
}
