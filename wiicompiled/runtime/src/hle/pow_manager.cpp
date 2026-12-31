// mkw100: the POW block in races of more than 12 players.
//
// Item::PowMgr (0x28 bytes, Item::PowMgr::CreateInstance 0x807B1BC0, global 0x809C3660) keeps
// `u8 hit[12]` at +9 (which players the POW affects), a state byte at +0x15 and the local
// screens' Item::PowScreen*[4] at +0x18. DeployPow (0x807B1DB4) sets hit[i] for every item player
// (count: the byte at 0x809C38B8, read once on entry), CreateShockwave (0x807B20BC) and
// AnimateModel (0x807B1EEC) read them in loops over the same count. With 24 players hit[15..] land
// on the screen pointers (a call through them from AnimateModel).
//
// Expanded solo GP and VS store the additional eligibility flags on the host and pass
// a widened temporary view to CreateShockwave. Its damage/dodge logic stays stock.
// Local-screen animation still uses the original twelve-slot view (local P1 is
// slot zero). Other modes retain the earlier safety clamp. <=12 is unchanged.

#include "pow_manager.h"

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "save_state.h"

#include <cstdint>
#include <array>
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "hle/tv_camera.h"
#include "runtime_log.h"

namespace {

constexpr uint32_t kItemPlayerCount = 0x809C38B8;  // u8, Item::Manager's player count source
constexpr uint8_t kPowHitSlots = 12;
std::array<uint8_t, PlayerSlots::kMaxPlayers> expandedHits{};
MKW_SAVE_STATE(expandedHits);
bool ExpandedSolo() {  // GP (0) or VS (1), offline, no teams
    const uint32_t rd=Memory::Read32(MKW_GADDR(809BD728));
    return rd && WideBytes::Read(rd+0x24)>12 && WideBytes::Read(rd+0x24)<=expandedHits.size() &&
        Memory::Read32(rd+0xB70)<=1 && Memory::Read32(rd+0xB74)==0 && !(Memory::Read32(rd+0xB90)&2);
}

void WithClampedCount(CpuContext* ctx, void (*next)(CpuContext*)) {
    const uint32_t count = WideBytes::Read(kItemPlayerCount);
    if (count <= kPowHitSlots) {
        next(ctx);
        return;
    }
    WideBytes::Write(kItemPlayerCount, kPowHitSlots);
    next(ctx);
    WideBytes::Write(kItemPlayerCount, count);
}

} // namespace

// PowMgr+0 counts down from 159 with every race frame; the shocks come at 143, 95 and 45 (Item::PowMgr::Update 0x807B22F8), only the
// last one hits (Kart::Damage::SetPOWParams 0x80567524).
int32_t PowBlock::FramesUntilSmash(uint32_t racer) {
    const uint32_t self = Memory::Read32(0x809C3660u);
    if (!Memory::IsObjectRam(self)) return kNoPow;
    const int32_t left = static_cast<int32_t>(Memory::Read32(self));
    if (left <= 0) return kNoPow;
    const bool expanded = ExpandedSolo();
    if (racer >= (expanded ? uint32_t(expandedHits.size()) : kPowHitSlots)) return kNoPow;
    return (expanded ? expandedHits[racer] : Memory::Read8(self + 9 + racer)) != 0 ? left - 45 : kNoPow;
}

extern "C" void PowMgr_DeployPow_807b1db4(CpuContext* ctx) {
    const uint32_t self=ctx->gpr[3], owner=ctx->gpr[4];
    const bool expand=ExpandedSolo() && static_cast<int32_t>(Memory::Read32(self))<=0;
    WithClampedCount(ctx, MKW_GUEST_NEXT(807B1DB4));
    if (expand) {
        const uint32_t count=WideBytes::Read(kItemPlayerCount);
        const uint32_t info=Memory::Read32(MKW_GADDR(809BD730));
        const uint32_t players=Memory::Read32(info+0xC);
        const uint32_t rank=WideBytes::Read(Memory::Read32(players+4*owner)+0x20);
        for (uint32_t i=0;i<count;++i) {
            expandedHits[i]= i<12 ? Memory::Read8(self+9+i) :
                (i!=owner && WideBytes::Read(Memory::Read32(players+4*i)+0x20)<=rank);
        }
        uint32_t targets=0, extraTargets=0;
        for (uint32_t i=0;i<count;++i) { targets+=expandedHits[i]!=0; extraTargets+=(i>=12 && expandedHits[i]!=0); }
        RT_LOGF("local-vs", "POW deployment: owner=%u racers=%u targets=%u extraTargets=%u\n",owner,count,targets,extraTargets);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x807B1DB4, PowMgr_DeployPow_807b1db4, "PowMgr_DeployPow_807b1db4");

extern "C" void PowMgr_AnimateModel_807b1eec(CpuContext* ctx) {
    // The picture asks whether the player's racer is hit, or used it: watching another racer, whether that one is. The answer from
    // when it comes down (step 1) holds until it is gone.
    static int seen = -1;  // -1: the player's own; else bit 0: hit, bit 1: it is theirs
    MKW_SAVE_STATE_OWN(seen);
    const uint32_t self=ctx->gpr[3], step=ctx->gpr[4];
    if (step==1) {
        const int shown=ExpandedSolo() ? TvCamera::Shown() : -1;
        seen= shown<=0 ? -1 : (expandedHits[uint32_t(shown)]!=0 ? 1 : 0) | (WideBytes::Read(self+8)==uint32_t(shown) ? 2 : 0);
    }
    if (seen<0 || !ExpandedSolo()) { WithClampedCount(ctx, MKW_GUEST_NEXT(807B1EEC)); return; }
    const uint32_t owner=WideBytes::Read(self+8); const uint8_t hit=Memory::Read8(self+9);
    WideBytes::Write(self+8, (seen&2)!=0 ? 0 : 1);
    Memory::Write8(self+9, (seen&1)!=0 ? 1 : 0);
    WithClampedCount(ctx, MKW_GUEST_NEXT(807B1EEC));
    WideBytes::Write(self+8, owner);
    Memory::Write8(self+9, hit);
}
REGISTER_NATIVE_WRAPPER_AS(0x807B1EEC, PowMgr_AnimateModel_807b1eec, "PowMgr_AnimateModel_807b1eec");

extern "C" void PowMgr_CreateShockwave_807b20bc(CpuContext* ctx) {
    if (ExpandedSolo()) {
        // This function reads only owner (+8) and hit flags (+9+i) from PowMgr.
        // A temporary widened view avoids overwriting its live state/screens.
        // Keep the caller linkage area separate from that view.
        // Past 4096 racers it is a fixed table instead: 10 KB is too much of the game's stack.
        const uint32_t self=ctx->gpr[3], sp=ctx->gpr[1], racers=WideBytes::Read(kItemPlayerCount);
        const uint32_t reserve=racers>4096 ? 0 : ((32+9+4096+15)/16)*16;
        const uint32_t view=racers>4096 ? ArrayOverflow::kPowView : sp-reserve+32;
        WideBytes::Write(view+8,WideBytes::Read(self+8));
        for (uint32_t i=0;i<racers;++i) Memory::Write8(view+9+i,expandedHits[i]);
        ctx->gpr[1]=sp-reserve; ctx->gpr[3]=view;
        try { MKW_GUEST_NEXT(807B20BC)(ctx); }
        catch (...) { ctx->gpr[1]=sp; throw; }
        ctx->gpr[1]=sp;
        return;
    }
    WithClampedCount(ctx, MKW_GUEST_NEXT(807B20BC));
}
REGISTER_NATIVE_WRAPPER_AS(0x807B20BC, PowMgr_CreateShockwave_807b20bc, "PowMgr_CreateShockwave_807b20bc");
