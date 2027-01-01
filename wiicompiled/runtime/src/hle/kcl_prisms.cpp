// mkw100: the game's test of a sphere against the triangles of a course, without its detours.
//
// KColData keeps the course as prisms: a triangle's plane, the planes through its three edges and a height. For every wheel and every
// box of a kart the game takes the list of prisms round it and looks for the next one that the sphere touches (0x807C0884 and two
// variants). A racer asks about 18 times a step, and with 10,000 racers that was a tenth of all the karts' work: not the arithmetic,
// but the processor guessing wrong at each of the four tests that most prisms fail, one after the other.
//
// Here the four tests are one, and what comes after them is the game's own calculation, operation by operation with the same roundings
// (this file is compiled without -ffast-math, see runtime/CMakeLists.txt).
//
// A mod that changes one of the three functions gets its own.
// Test: MKW100_TEST_PLAIN_PRISMS=1 leaves everything to the game's functions; the trajectories are the same.

#include "abi_bridge.h"
#include "guest_abi/access_trace.h"
#include "guest_flat_memory.h"
#include "guest_function_imports.h"
#include "isa/ppc_isa_float.h"
#include "memory.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace {

uint8_t* KclPrisms_At(uint32_t address) { return MKW_FLAT_GUEST_BASE + address; }
uint32_t KclPrisms_U32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return __builtin_bswap32(v); }
uint32_t KclPrisms_U16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return __builtin_bswap16(v); }
float KclPrisms_F32(const uint8_t* p) { return std::bit_cast<float>(KclPrisms_U32(p)); }
void KclPrisms_Put(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(p, &v, 4); }

struct KclPrisms_Vec { float x, y, z; };
KclPrisms_Vec KclPrisms_Read(const uint8_t* p) { return {KclPrisms_F32(p), KclPrisms_F32(p + 4), KclPrisms_F32(p + 8)}; }
// The game's paired singles round y first, then x in one step with it, then z.
float KclPrisms_Dot(const KclPrisms_Vec& a, const KclPrisms_Vec& b) { return PpcFusedMultiplyAddFloatInline(a.x, b.x, a.y * b.y) + a.z * b.z; }

// KColData: positions +0, normals +4, prisms +8, the prisms' thickness +0x10, the sphere +0x3C, what it moved +0x54, its radius +0x60,
// the kinds of ground asked for +0x64, the place in the list +0x68 (one before the next prism; the list ends with 0).
struct KclPrisms_Query {
    uint8_t* data;
    const uint8_t *positions, *normals, *prisms;
    uint32_t list;
    float radius, zero;
#if defined(__aarch64__)
    float32x4_t centre;
#else
    KclPrisms_Vec centre;
#endif
};

// Which of the game's three functions: a prism that the sphere touches from above (0x807C0884), any that it touches (0x807C1514), or
// one that comes into question for the next frames and is not among those noted already (0x807C0F00).
enum class KclPrisms_Kind { FromAbove, Any, New };

struct KclPrisms_Prism {
    const uint8_t* at;
    KclPrisms_Vec from;     // from its corner to the sphere
    float edge[3], plane;   // how far the sphere's middle is outside of each edge and above the plane
};

#if defined(__aarch64__)
float32x4_t KclPrisms_Four(const uint8_t* p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(p))); }
#endif

// The four tests; false: the sphere cannot touch this prism.
bool KclPrisms_Near(const KclPrisms_Query& q, uint32_t index, KclPrisms_Prism& p) {
    p.at = q.prisms + 16 * index;
    const uint8_t* const corner = q.positions + 12 * KclPrisms_U16(p.at + 4);
    const auto normal = [&](uint32_t offset) { return q.normals + 12 * KclPrisms_U16(p.at + offset); };
#if defined(__aarch64__)
    const float32x4_t from = vsubq_f32(q.centre, KclPrisms_Four(corner));
    const float32x4_t a = KclPrisms_Four(normal(8)), b = KclPrisms_Four(normal(10)), c = KclPrisms_Four(normal(12)), n = KclPrisms_Four(normal(6));
    const float32x4_t ab = vzip1q_f32(a, b), abz = vzip2q_f32(a, b), cn = vzip1q_f32(c, n), cnz = vzip2q_f32(c, n);
    const auto low = [](float32x4_t s, float32x4_t t) { return vcombine_f32(vget_low_f32(s), vget_low_f32(t)); };
    const float32x4_t x = low(ab, cn), y = vcombine_f32(vget_high_f32(ab), vget_high_f32(cn)), z = low(abz, cnz);
    const float32x4_t along = vaddq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(y, from, 1), x, from, 0), vmulq_laneq_f32(z, from, 2));
    const float32x4_t past = vsubq_f32(along, vsetq_lane_f32(KclPrisms_F32(p.at), vdupq_n_f32(0), 2));
    const uint32x4_t out = vcgeq_f32(past, vdupq_n_f32(q.radius));
    const uint32x4_t above = vcleq_f32(vsubq_f32(vdupq_n_f32(q.radius), along), vdupq_n_f32(q.zero));
    if (vmaxvq_u32(vcopyq_laneq_u32(out, 3, above, 3)) != 0) return false;
    float f[4], e[4];
    vst1q_f32(f, from);
    vst1q_f32(e, past);
    p.from = {f[0], f[1], f[2]};
    p.edge[0] = e[0], p.edge[1] = e[1], p.edge[2] = e[2], p.plane = vgetq_lane_f32(along, 3);
#else
    const KclPrisms_Vec at = KclPrisms_Read(corner);
    p.from = {q.centre.x - at.x, q.centre.y - at.y, q.centre.z - at.z};
    p.edge[0] = KclPrisms_Dot(p.from, KclPrisms_Read(normal(8)));
    p.edge[1] = KclPrisms_Dot(p.from, KclPrisms_Read(normal(10)));
    p.edge[2] = KclPrisms_Dot(p.from, KclPrisms_Read(normal(12))) - KclPrisms_F32(p.at);
    p.plane = KclPrisms_Dot(p.from, KclPrisms_Read(normal(6)));
    if ((p.edge[0] >= q.radius) | (p.edge[1] >= q.radius) | (p.edge[2] >= q.radius) | (q.radius - p.plane <= q.zero)) return false;
#endif
    return true;
}

bool KclPrisms_Begin(const CpuContext* ctx, KclPrisms_Query& q) {
    q.data = KclPrisms_At(ctx->gpr[3]);
    q.list = KclPrisms_U32(q.data + 0x68);
    if (q.list == 0) return false;
    q.positions = KclPrisms_At(KclPrisms_U32(q.data));
    q.normals = KclPrisms_At(KclPrisms_U32(q.data + 4));
    q.prisms = KclPrisms_At(KclPrisms_U32(q.data + 8));
    q.radius = KclPrisms_F32(q.data + 0x60);
    q.zero = KclPrisms_F32(KclPrisms_At(0x808A66D8));
#if defined(__aarch64__)
    q.centre = KclPrisms_Four(q.data + 0x3C);
#else
    q.centre = KclPrisms_Read(q.data + 0x3C);
#endif
    return true;
}

// The next prism that passes the four tests; false at the end of the list.
bool KclPrisms_Next(KclPrisms_Query& q, KclPrisms_Prism& p) {
    for (;;) {
        q.list += 2;
        const uint32_t index = KclPrisms_U16(KclPrisms_At(q.list));
        if (index == 0) {
            KclPrisms_Put(q.data + 0x68, 0);
            return false;
        }
        if (KclPrisms_Near(q, index, p)) return true;
    }
}

// How far a sphere at this prism's edge reaches below its plane, squared, from the two edges it is outside of the most; false: not at all.
// With one edge far enough ahead of the other the nearest point lies on it, otherwise in the corner between the two.
template <KclPrisms_Kind kKind>
bool KclPrisms_Edge(const KclPrisms_Query& q, const KclPrisms_Prism& p, int most, float& square) {
    const float* const e = p.edge;
    const float radius2 = q.radius * q.radius;
    const int other = most == 0 ? (e[1] > e[2] ? 1 : 2) : most == 1 ? (e[2] > e[0] ? 2 : 0) : (e[0] > e[1] ? 0 : 1);
    const KclPrisms_Vec n[2] = {KclPrisms_Read(q.normals + 12 * KclPrisms_U16(p.at + 8 + 2 * most)),
                                KclPrisms_Read(q.normals + 12 * KclPrisms_U16(p.at + 8 + 2 * other))};
    const float cosine = KclPrisms_Dot(n[0], n[1]);
    if (cosine * e[most] > e[other]) {
        square = radius2 - e[most] * e[most];
        return kKind != KclPrisms_Kind::Any || !(e[most] > p.plane);
    }
    // The game has the corners as (0, 1), (1, 2) and (2, 0).
    const bool first = (most + 1) % 3 == other;
    const KclPrisms_Vec &a = n[first ? 0 : 1], &b = n[first ? 1 : 0];
    const float ea = e[first ? most : other], eb = e[first ? other : most];
    const float one = KclPrisms_F32(KclPrisms_At(0x808A66E4));
    const float ta = (cosine * eb - ea) / (cosine * cosine - one), tb = eb - ta * cosine;
    const float x = a.x * ta + b.x * tb, y = a.y * ta + b.y * tb, z = a.z * ta + b.z * tb;
    const float away = PpcFusedMultiplyAddFloatInline(z, z, x * x) + y * y;
    square = radius2 - away;
    if (kKind == KclPrisms_Kind::Any && away > p.plane * p.plane) return false;
    return !(square <= q.zero);
}

// The game's square root (0x80085040): the processor's estimate of 1 / root and one step of Newton's.
float KclPrisms_Root(const CpuContext* ctx, float square) {
    const float half = KclPrisms_F32(KclPrisms_At(ctx->gpr[2] - 28972)), three = KclPrisms_F32(KclPrisms_At(ctx->gpr[2] - 28968));
    const double guess = PPC_Frsqrte(square);
    const float guess2 = PpcForceSingleValueInline(guess * PpcForce25BitInline(guess));
    const float step = PpcRoundedMaddInline<true, true, false>(guess2, square, three);
    return square * (step * PpcForceSingleValueInline(guess * half));
}

// The prisms noted already: u16 numbers from +0x8C, their end +0x28C.
bool KclPrisms_Noted(const KclPrisms_Query& q) {
    const uint32_t start = uint32_t(q.data - KclPrisms_At(0)) + 0x8C;
    const uint8_t* const index = KclPrisms_At(q.list);
    for (uint32_t at = KclPrisms_U32(q.data + 0x28C) - 2; at >= start; at -= 2)
        if (std::memcmp(KclPrisms_At(at), index, 2) == 0) return true;
    return false;
}

// What the game does with a prism that passed the four tests: how deep the sphere is in it, or false.
template <KclPrisms_Kind kKind>
bool KclPrisms_Touches(const CpuContext* ctx, const KclPrisms_Query& q, const KclPrisms_Prism& p, float& depth) {
    depth = q.radius - p.plane;
    const float thickness = KclPrisms_F32(q.data + 0x10);
    if (thickness <= depth && (kKind != KclPrisms_Kind::New || thickness + q.radius <= depth)) return false;
    const uint32_t kind = 1u << (KclPrisms_U16(p.at + 14) & 31);
    if ((kind & KclPrisms_U32(q.data + 0x64)) == 0) return false;
    const KclPrisms_Vec up = KclPrisms_Read(q.normals + 12 * KclPrisms_U16(p.at + 6)), moved = KclPrisms_Read(q.data + 0x54);
    if (kKind == KclPrisms_Kind::FromAbove && (kind & 0x5070000) != 0 && KclPrisms_Dot(moved, up) > q.zero) return false;  // solid from above only
    if (kKind == KclPrisms_Kind::New && KclPrisms_Noted(q)) return false;

    const float* const e = p.edge;
    const int most = e[0] > e[1] ? (e[0] > e[2] ? 0 : 2) : (e[1] > e[2] ? 1 : 2);
    bool inside = e[most] <= q.zero;
    if (!inside) {
        float square;
        if (!KclPrisms_Edge<kKind>(q, p, most, square)) return false;
        if (square < p.plane * p.plane || !(square >= q.zero)) return false;
        depth = (square <= q.zero ? q.zero : KclPrisms_Root(ctx, square)) - p.plane;
        if (depth <= q.zero) return false;
    }
    if (kKind != KclPrisms_Kind::FromAbove || (inside && !(p.plane < q.zero))) return true;
    // The sphere's middle is below the plane, or it only touches an edge: it must have come from above.
    const KclPrisms_Vec before{p.from.x - moved.x, p.from.y - moved.y, p.from.z - moved.z};
    return !(KclPrisms_Dot(before, up) < q.zero);
}

// Who answers is decided once for each function: a mod's or code's own version of it, a build that needs or records every guest access
// one by one, and the test get the function that is there.
bool KclPrisms_Leave(uint32_t function) {
    return GuestFlat::RequiresCheckedAccess() || AccessTrace::kEnabled || std::getenv("MKW100_TEST_PLAIN_PRISMS") != nullptr ||
           GuestFunctions::NextTranslation(function) != GuestFunctions::BaseTranslation(function);
}

// The next prism from the list's place on; false: none is left, and the list's place is 0.
template <KclPrisms_Kind kKind>
bool KclPrisms_Find(const CpuContext* ctx, KclPrisms_Query& q, KclPrisms_Prism& p, float& depth) {
    if (!KclPrisms_Begin(ctx, q)) return false;
    while (KclPrisms_Next(q, p)) {
        if (!KclPrisms_Touches<kKind>(ctx, q, p, depth)) continue;
        KclPrisms_Put(q.data + 0x68, q.list);
        return true;
    }
    return false;
}

// bool (this, float* depth, Vec3* normal, u16* kind); each of the three may be null.
template <KclPrisms_Kind kKind>
void KclPrisms_Answer(CpuContext* ctx) {
    KclPrisms_Query q;
    KclPrisms_Prism p;
    float depth;
    const bool found = KclPrisms_Find<kKind>(ctx, q, p, depth);
    if (found) {
        if (ctx->gpr[4] != 0) KclPrisms_Put(KclPrisms_At(ctx->gpr[4]), std::bit_cast<uint32_t>(depth));
        if (ctx->gpr[5] != 0) std::memcpy(KclPrisms_At(ctx->gpr[5]), q.normals + 12 * KclPrisms_U16(p.at + 6), 12);
        if (ctx->gpr[6] != 0) std::memcpy(KclPrisms_At(ctx->gpr[6]), p.at + 14, 2);
    }
    ctx->gpr[3] = found;
}

}  // namespace

extern "C" void KclPrisms_FromAbove_807c0884(CpuContext* ctx) {
    static const bool leave = KclPrisms_Leave(MKW_GADDR(807C0884));
    if (leave) return MKW_GUEST_NEXT(807C0884)(ctx);
    KclPrisms_Answer<KclPrisms_Kind::FromAbove>(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807C0884, KclPrisms_FromAbove_807c0884, "KclPrisms_FromAbove_807c0884");

extern "C" void KclPrisms_Any_807c1514(CpuContext* ctx) {
    static const bool leave = KclPrisms_Leave(MKW_GADDR(807C1514));
    if (leave) return MKW_GUEST_NEXT(807C1514)(ctx);
    KclPrisms_Answer<KclPrisms_Kind::Any>(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807C1514, KclPrisms_Any_807c1514, "KclPrisms_Any_807c1514");

// bool (this)
extern "C" void KclPrisms_New_807c0f00(CpuContext* ctx) {
    static const bool leave = KclPrisms_Leave(MKW_GADDR(807C0F00));
    if (leave) return MKW_GUEST_NEXT(807C0F00)(ctx);
    KclPrisms_Query q;
    KclPrisms_Prism p;
    float depth;
    ctx->gpr[3] = KclPrisms_Find<KclPrisms_Kind::New>(ctx, q, p, depth);
}
REGISTER_NATIVE_WRAPPER_AS(0x807C0F00, KclPrisms_New_807c0f00, "KclPrisms_New_807c0f00");
