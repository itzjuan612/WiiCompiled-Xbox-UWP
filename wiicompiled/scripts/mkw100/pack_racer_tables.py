#!/usr/bin/env python3
"""Give a Pulsar pack's per-racer tables sized for 12 racers room for 255, as translator sites.

    python -I scripts/mkw100/pack_racer_tables.py <Code.pul> --profile item-fever \\
        --sites projects/mkwii/mkw100/array-sites.txt --shadow 0x82E00000 \\
        [--write-sites] [--write-tables runtime/src/hle/item_fever_racer_tables.inc] [--report FILE]

Item Fever was written for 12 racers: its effects keep to racers 0..11 (`cmpwi/cmplwi rX, 12`)
and their state lives in static tables of 12 elements. This finds those tables and gives each a
shadow for elements 12..254 the way array-sites.txt does for the tables listed there by hand:

1. Tables. Per function, registers are tracked through straight-line code: a module address
   (lis/addi with a relocation, plus addi offsets), a racer index (a register the function compares
   with 12, or a copy) and a scaled index (rlwinm/slwi or mulli of one). A module address used as
   the base of an indexed load/store or an add with a scaled racer index is a table of 12 elements
   of that size. Tables already shadowed by a site list, tables inside the module's initialised
   data and tables whose 12 elements overlap another's are left out (reported).
2. Sites. Every indexed access to a table, in any function, becomes an `index` (table in rA),
   `indexb` (table in rB) or `indexadd` (add) site: the runtime helpers only act when the base is
   the table and the offset reaches element 12, so the sites change nothing for racers 0..11.
3. Guards. A compare with 12 becomes a `cmpimm 255` site when the compared register (or a copy, or
   a value scaled from it) reaches only shadowed tables and game functions that take any racer
   (Kart::Manager::GetKartPlayer, ...) and is not the counter of a loop that also steps a pointer
   through a table (which would walk past it). Every other compare stays and is reported.

--write-sites replaces the generated block in the site list (between the BEGIN/END markers);
--write-tables writes the table list the runtime uses to reset the shadows at race start.
"""
import argparse
import collections
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pul_hooks import parse_pul  # noqa: E402

MODULE_BASE = 0x81800000
INLINE = 12
BIG_TABLE = 24  # a left-out table holding this many racers or more bounds a check instead of blocking it

# Indexed accesses checked by hand: not racer-indexed, or a game array the game bounds itself; ignored
# as untracked-base uses (Item
# Fever 1.1.2 module offsets; another build's offsets match nothing here):
NOT_RACER_SITES = {
    # 0x59d4c (a kart's model visibility, called by the Boo Mushroom's ghost 0x5821c via 0x5e3ec):
    # r3 is a model object, r29 / r30 loop counters capped at 4 over its arrays. The caller's racer
    # number only looks passed in because r3 held it earlier in that caller.
    0x5a32c, 0x5a408,
    # 0x5f268 (the Black Bob-omb's slots, called by 0x57bbc with an object in r3): r29 is a slot
    # number from 0x5ee30 into 8-slot tables at 0x818BE3A8.
    0x5f2d4, 0x5f2dc, 0x5f2ec, 0x5f2f0, 0x5f3fc, 0x5f404,
    0x60fd0,  # 0x60f38, same caller and slots
    # 0x853b0: `lwzx` into the u32[12] at 0xcf9d0 by the racer number its loops at 0x85544 / 0x856c0
    # find for a kart; those loops stop at min(racers, 12) (0x85530 / 0x856ac, kept), so it is below 12.
    0x85588, 0x85704,
    # 0x3aee8: the same table at 0x3b23c, by its loop counter r16 (`rlwinm 2, 22, 29`), the loop stopping at
    # min(racers, 12) (0x3b1cc, kept).
    0x3b23c,
    # 0x3f8e4's first loop (0x3f95c): tables at 0xb3f04 / 0xb3fb4 by the slot 0x3bb38 returns (0..23, the
    # registry of item objects), not by a racer.
    0x3fa08, 0x3fa0c,
    # 0x34ba0 (Item Fever's race reset): its loops clear the Penguin Suit's u32[12] tables 0xb10d0 / 0xb1810
    # through a byte offset stepped by 4 (`addi r3, r3, 4`, 12 times by ctr), not a racer number; the
    # shadows start at the shared value (ReadyRacerTables).
    0x34d74, 0x34dfc,
    # 0x3219c (called by the Penguin Suit's pass 0x33ba8 with a racer in r3): r3 is reused as a byte offset
    # in its 3x3 matrix loops (`li r3, 0` at 0x32658).
    0x32660, 0x326fc,
    # 0x75758 (a thrown Thunder Cloud reaches a racer): r3 is the cloud's slot (0..11, from 0x770d4) here.
    0x757fc, 0x75814, 0x7583c,
    # 0x8f89c (the clouds lying on the road, one pass per frame): cloud slots, from 0x770d4 or its loop.
    0x8f960, 0x8f974, 0x8fefc, 0x8ff20,
    # 0x33ba8 (the Penguin Suit's pass): a 3-float copy through byte offsets (r0 = r4 + 4); r0 only looks
    # like a racer because the function compares it with 12 elsewhere (the racer count clamp, 0x33c00).
    0x3449c, 0x344a0,
}
# `lbzux rD, rA, rB` (load, then rA = the address) on a [12] table, checked by hand: an index site like
# lbzx (the translator moves the table register; the address written back is then the shadow's).
UPDATE_INDEX_SITES = {
    # 0x33ba8 (the Penguin Suit's pass): `lbzux r0, r3(racer), r0(0xb1140)`, r3 then stored through at
    # 0x33df0 and read at 0x33e00.
    0x33dcc,
}
# Item Fever functions whose parameter registers are not racer numbers, checked by hand (a caller's
# racer only looks passed in because the register held it earlier in the caller).
NOT_RACER_PARAMS = {
    0x5f268: set(range(3, 11)), 0x60f38: set(range(3, 11)),  # the Black Bob-omb's slots: 0x57bbc passes an item object
    0x393dc: {3},  # an item object's slot in the 24-entry registry at 0xb3f04 (0x3bb38), not a racer
    0x39c30: {3}, 0x3ce2c: {3},  # the same slots (each checks r3 <= 23 itself)
    0x3bbb8: {3},  # an item object (0x3f8e4's first loop, its only caller), looked up in that registry
    0x3d3cc: {3},  # an ice block's slot (0..5, from 0xa2e64 or a slot loop), every caller
    0x3d7e8: set(range(3, 11)),  # the same slot, a stack buffer, a position and a Kart::Player (both callers)
    0x771ec: set(range(3, 11)),  # the cloud's strike time by a setting: no parameters (0x771a8)
    0x7a3ac: {3},  # an item id (is there room for one more), its caller 0x7a5a0 passes the item picked up
    0x32838: set(range(3, 11)),  # a setting read (0x1607c on the settings at 0xa5afc, r4 = 0): no parameters
}
# Racer-indexed accesses to game arrays MKW100 sizes for every racer, each checked by hand; they count
# as a racer use that is safe past 12, like a call to a racer function (RACER_TAKERS).
GAME_ARRAY_SITES = {
    # 0x5a4c8 (a racer's effects on or off, same caller): the game's effect manager (0x809C21D0)
    # array of Effects::Player at +0x68, read only below that manager's own count (+0x0).
    0x5a510,
    # The Boo Mushroom's steal (0x58074, 0x57d98, 0x5e710): Item::Manager's Item::Players (+0x14, 0x248 each),
    # which MKW100 sizes for every racer, indexed only below the manager's count (+0x10).
    0x58128, 0x57e14, 0x57e24, 0x5e76c, 0x5e7f0, 0x5e80c,
    0x58e7c, 0x58ed8,  # 0x58e40 / 0x58e9c: a racer's held item / its count
    0x3c38c,  # 0x3c2a4 (the same Item::Players, below the count)
    # 0x58af0: Racedata's player entries (0xF0 each); the `mulli 0xF0` at 0x58b14 is a player-slot site
    # (player-slot-sites.txt), so racers 12+ read their own entry in the overflow region.
    0x58b18, 0x47900,  # 0x478dc too: its `mulli 0xF0` at 0x478fc is a player-slot site
    # 0x35cdc (are two racers on the same team; checked by the freeze 0x3e0c8 and the Boo Mushroom's
    # pass-through): the same Racedata entries, its `mulli 0xF0` at 0x35d28 / 0x35d30 player-slot sites.
    0x35d2c, 0x35d38,
    # 0x2deb4 (the Pull Star's grab): the owner's Item::Player (Item::Manager +0x14, 0x248 each), the owner
    # being a racer of this race, so below the manager's count.
    0x2df88,
    # 0x3db60 (the freeze taking the victim's tethered item): the victim's Item::Player, checked against
    # the manager's count (+0x10) just before.
    0x3dc28,
    # 0x34780 (is a racer in a Penguin Suit, asked by the freeze): its Item::Player, below the count.
    0x34820,
    0x32f58,  # 0x32eec (the Penguin Suit taken off, called by 0x34780): the same Item::Player, below the count
    # 0x33ba8 (the Penguin Suit's pass): the racer's Item::Player (r18 = racer * 0x248), each below the
    # manager's count (0x33fb0, 0x34014).
    0x33fd8, 0x34020,
    # 0x32b14 / 0x32bc8 (a racer's effects paused / resumed): the effect manager's Effects::Player array
    # (+0x68), below the manager's count (FORCE_RAISE 0x32b50 / 0x32bf8).
    0x32b68, 0x32c10,
    0x7a614,  # 0x7a5a0 (a racer picks up an item from the road): its Item::Player, below the count
    0x8fd9c,  # 0x8f89c (the clouds on the road): the Item::Player of each racer below Kart::Manager's count
    0x7dea0,  # 0x7de60 (a frozen racer's effects): the same array (FORCE_RAISE 0x7de60)
    # 0x330a0 (a racer uses the Penguin Suit): Racedata's player entry (is the user a local player); its
    # `mulli 0xF0` at 0x331e4 is a player-slot site. Kept at 12, racers 12+ never put the suit on.
    0x331e8,
}
# [12] tables whose only references inside 12 elements are the table's own members (fields of element 0,
# element 1 from a loop pointer), checked by hand; their end is the next relocation or table instead.
# The Boo Mushroom's per-racer state (0x51a04, 0x51c68, 0x53114, 0x5334c, 0x55c34 ...): with them at 12,
# its steal (0x58074 -> 0x57d98) never took from racers 12+.
OWN_MEMBERS_ONLY = {
    0xbdbd4,  # 4 each; member +0x4 (loop pointer; 0x558c8, 0x561ac, 0x562f8), ends at 0xbdc04
    0xbdc04,  # 0x8C each; members +0x2, +0x4 (0x55c34), +0x8C (loop pointer)
    0xbe304,  # 0x40 each; members +0x1 (0x562f8, 0x56584), +0x40 (loop pointer)
    0xcd324,  # u8 each: the boost of a mushroom picked up in a spin; +0x1 is 0x7cc00's loop pointer (reset)
}
# Tables in the module's initialised data shadowed all the same, checked by hand: Item Fever's race
# reset writes every element (the shadow takes that value when a race starts, ReadyRacerTables).
INITIALISED_TABLES = {
    # u8[12] (0xFF at boot only for element 0) set to 0xFF for all 12 by 0x30e7c's reset loop; the
    # Pull Star's grab (0x2deb4) writes the owner's, 0x2e214 reads one.
    0xa2df8: 'the Pull Star grab state, reset to 0xFF for all racers by 0x30e7c',
    # u8[12] ice-block slot (0..5, 0xFF none) of each frozen racer (0x3db60 sets, 0x3ddac / 0x3f8e4 clear);
    # 0xFF at boot only for element 0, so item_fever.cpp starts the shadow at 0xFF.
    0xa2e64: 'the freeze ice-block slot per racer; shadow started at 0xFF by item_fever.cpp',
}
# Compares kept at 12 although their racer uses are shadowed, checked by hand: the bound also limits
# a second index into a [12][12] table, whose rows are widened but whose columns are not.
KEEP_AT_12 = {
    # 0x58414 (the Boo Mushroom passing through racers): r19 = min(racer count, 12) bounds both the
    # Boo user (row of the 0xc0278 table, u16[12] per racer) and the racer passed through (column,
    # 0x584a8 / 0x58628 / 0x58694). Raised, columns 12+ ran off each row; from row 11 into the race
    # hook list at 0xc0398: its per-frame countdown overwrote the hook node, so the next race's load
    # (or a restart) jumped to garbage. Any race of more than 12 did it, no Boo needed; headless
    # one-race runs never reload, so only menu play and MKW100_TEST_SERIES runs showed it.
    0x58450: 'bounds a column of the [12][12] table 0xc0278 (the Boo Mushroom pass-through counters)',
    0x85530: 'bounds the search whose result 0x85588 reads 0xcf9d0 with (NOT_RACER_SITES)',
    0x856ac: 'bounds the search whose result 0x85704 reads 0xcf9d0 with (NOT_RACER_SITES)',
    0x3b1cc: 'bounds the loop whose counter 0x3b23c reads 0xcf9d0 with (NOT_RACER_SITES)',
}
# Loop counters raised although their function also has a pointer-stepping loop, checked by hand: the
# loop they bound steps no pointer itself.
LOOP_COUNTER_OK = {
    # 0x3f8e4 (the freeze's per-frame pass: thaw countdown, ice block): its racer loop 0x3fb88..0x3ffcc
    # indexes every table by the racer (r29 / r20) and its ice blocks by slot; the pointer loops are the
    # other ones (0x3f95c, 0x3fa64, 0x3fff8, 0x4007c). The last two, over racers 0..11 and the 6 slots,
    # are completed for racers 12+ by item_fever.cpp (FreezePast12).
    0x3ffd4: 'the freeze pass racer loop (0x3fb88), no pointer stepped in it',
}
# Compares whose racer is only passed on to Item Fever functions the analysis cannot follow, raised
# after checking those functions by hand (no [12] table of their own, or their own guard).
PASSED_ON_SAFE = {
    # 0x2deb4 (the Pull Star grabbing a racer): the grabbed racer r4 is only stored as a value and passed
    # to 0x2fba8, which stores it as a value into hook slots and passes it to 0x2e2f0: its own
    # `cmplwi 12` guard (raised), Kart::Manager::GetKartPlayer and a sound on that kart.
    0x2def4: 'the Pull Star grab: the grabbed racer is only stored and passed to 0x2fba8 / 0x2e2f0',
    # 0x3e0c8 (the freeze: Ice Flower, Penguin Suit): the victim r5 goes to 0x3e164 (its own guard, raised;
    # its tables and callees past 12: 0x3a08c / 0x39fd8 (0xcf9d0), 0x3db60 (0xa2e64), 0x35a3c (kept at 12, a
    # notification)), or, hit by its own item, nowhere (0x3bb38 takes the item object). Its thaw and ice
    # block run in 0x3f8e4's racer loop, raised with it (LOOP_COUNTER_OK).
    0x3e0d0: 'the freeze: the victim goes to 0x3e164, whose racer uses are all past 12',
    # 0x7e950 (the end of a hit by an ice ball or a Penguin Suit, called by the kart hit hook 0x74fd0): the
    # racer hit goes to 0x7e21c, which starts its freeze (its own guard and every table past 12, and the
    # per-frame passes 0x7e298 / 0x7e79c run every racer). Kept at 12, no racer 12+ ever froze.
    # 0x4c714 (a thrown Thunder Cloud reaches the racer ahead that 0x4c3a8 picked): the racer goes to 0x58a20
    # (is it a ghost, its own guard) and to 0x75758. Kept at 12, the cloud vanished on reaching a racer 12+.
    0x4c76c: 'the thrown cloud: its target only goes to 0x58a20, which has its own guard',
    0x4c788: 'the thrown cloud: its target goes to 0x75758, raised with it',
    # 0x9021c (a cloud comes down for a racer, Item Rain): 0x770d4 (compares the clouds' owners), 0x8f798 and
    # Item::Manager's own spawn, and the number stored per cloud; its tables go by the cloud's slot.
    0x9025c: 'a rained cloud: every use of the racer it comes down for is safe past 12',
    # 0x75758 (that racer gets the cloud): 0x654bc, 0x74fb4 and 0x58a20 (their own guards), 0x770d4 (compares
    # the clouds' owners) and Item::Manager's own spawn (0x8079A298) for the racer.
    0x75768: 'the thrown cloud: every use of the racer it reaches is safe past 12',
    0x7e9b0: 'the ice hit: the racer hit goes to 0x7e21c, whose racer uses are all past 12',
}
# Raised compares capped by hand at what another, linked compare reaches.
RAISE_LIMIT = {
    # 0x8f89c (the clouds on the road): `count < 12 ? count : 12` racers are looked at, so a full race of
    # 255 needs 256 here (the count is a byte; the loop runs below it).
    0x8fd20: 256,
}
# Compares raised all the way although their function also indexes a table of BIG_TABLE elements or more
# by the same register, checked by hand: that table is indexed by something else in another loop.
NOT_THE_BIG_TABLE = {
    # 0x3f8e4 (the Goomba pass): 0xb5664 / 0xb7244 hold 24 wand shots, indexed only by the slot 0x3bb38
    # returns (0x3f9ac, 0x3f9d0, in the first loop). The racer loop 0x3fb88..0x3ffcc never touches them.
    0x3ffd4: 'the 24-element tables 0xb5664 / 0xb7244 are per wand shot, not per racer',
}
# Compares with no racer use the analysis can see, raised after checking by hand.
FORCE_RAISE = {
    # 0x32b14 / 0x32bc8 (a racer's effects paused / resumed by the freeze): min(effect manager's count, 12)
    # bounds an index into the manager's Effects::Player array (+0x68), which MKW100 sizes for every racer
    # (as 0x5a510, GAME_ARRAY_SITES); `rlwinm 2, 22, 29` scales it, so the analysis does not see it.
    0x32b50: 'clamps a racer to the effect manager count (its Effects::Player array holds every racer)',
    0x32bf8: 'clamps a racer to the effect manager count (its Effects::Player array holds every racer)',
    # 0x7de60 (a frozen racer's Effects::Player, null past 12): the same array, asked by every caller only
    # for a racer whose freeze timer runs, so a racer of this race.
    0x7de60: 'bounds a racer in the effect manager (its Effects::Player array holds every racer)',
}
# Racer loops whose counter the analysis cannot see as a racer, checked by hand: function -> counter
# register, treated as a racer from the function's start (as a racer parameter).
RACER_LOOPS = {
    # 0x33ba8 (the Penguin Suit's per-frame pass: timer, slot lock, item given back, freeze on contact):
    # r17 runs 0 .. min(racer count, 12) (the clamp at 0x33c00) and indexes every per-racer table.
    0x33ba8: {17},
}
RACERS = 255
XLOAD = {23, 87, 279, 343, 535, 599}          # lwzx lbzx lhzx lhax lfsx lfdx
XSTORE = {151, 215, 407, 663, 727}            # stwx stbx sthx stfsx stfdx
XFORM = XLOAD | XSTORE
XFLOAT = {535, 599, 663, 727}
ADD = 266
# X-form memory ops the sites do not rewrite (update forms, byte-reversed, string, cache ops):
# a racer-derived register in one makes its compare unsafe to raise.
XOTHER = {55, 119, 183, 247, 311, 375, 439, 567, 631, 695, 759, 534, 662, 790, 918, 597, 725,
          86, 246, 278, 470, 982, 1014}
# Game functions that take a racer index, and in which register.
RACER_TAKERS = {
    0x80590100: (4,),  # Kart::Manager::GetKartPlayer(this, idx)
    0x805900F4: (4,),  # Kart::Manager::GetKartPlayerById (same table)
    0x807BC908: (),    # (Item::PlayerInventory helper): not a racer taker; listed to be explicit
}
BEGIN = '# BEGIN generated by scripts/mkw100/pack_racer_tables.py (profile {profile}): do not edit by hand'
END = '# END generated by scripts/mkw100/pack_racer_tables.py (profile {profile})'


def word(blob, o):
    return struct.unpack('>I', blob[o:o + 4])[0]


def functions(blob, code, extra=()):
    """Function ranges: every stack-frame prologue and every call target inside the module (leaf
    functions have no prologue), each up to the next start."""
    starts = {o for o in range(0, code - 4, 4) if (word(blob, o) >> 16) == 0x9421}
    starts |= {e for e in extra if 0 <= e < code}
    starts = sorted(starts)
    for i, s in enumerate(starts):
        yield s, starts[i + 1] if i + 1 < len(starts) else code


def equality_test(blob, o, end, field):
    """True when the compare at o is only read as equal / not equal (its branch tests the EQ bit)."""
    for q in range(o + 4, min(end, o + 32), 4):
        w = word(blob, q)
        op = w >> 26
        if op == 16 or (op == 19 and ((w >> 1) & 0x3FF) in (16, 528)):  # bc, bclr, bcctr
            bo, bi = (w >> 21) & 31, (w >> 16) & 31
            if bo & 0x10:          # branch always: not a test of this compare
                continue
            if bi >> 2 == field:
                return (bi & 3) == 2
        if op in (10, 11) and ((w >> 23) & 7) == field:
            return False          # the field is set again before any branch reads it
    return False


def copied_from(blob, start, o, reg):
    """The register `reg` was copied, masked (clrlwi) or sign-extended from just before o, if any."""
    for q in range(o - 4, max(start, o - 24) - 4, -4):
        w = word(blob, q)
        op = w >> 26
        rd, ra, rb = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        if op == 21 and ra == reg:                                  # rlwinm reg, rS, 0, mb, 31
            return rd if rb == 0 and ((w >> 1) & 31) == 31 else None
        if op == 31 and ra == reg and ((w >> 1) & 0x3FF) in (444, 954, 922):  # mr / extsb / extsh
            return rd if ((w >> 1) & 0x3FF) != 444 or rd == rb else None
        if op == 31 and rd == reg and ((w >> 1) & 0x3FF) not in (151, 215, 407, 663, 727):
            return None
        if op in (14, 15, 7, 32, 34, 40, 42) and rd == reg:
            return None
    return None


class Func:
    """One linear pass over a function; records indexed accesses and compares with 12."""

    def __init__(self, blob, relocs, calls, start, end, seeds=()):
        self.start, self.end = start, end
        self.seeds = set(seeds) | RACER_LOOPS.get(start, set())  # registers holding a racer at the start
        self.module_calls = collections.defaultdict(list)  # racer reg -> (callee, arg reg)
        self.accesses = []     # (site, kind, base reg, idx reg, table addr or None, stride, racer src or None)
        self.guards = []       # (site, reg)
        self.unknown = collections.defaultdict(list)  # racer reg -> sites using it on an untracked base
        self.taken = collections.defaultdict(list)    # racer reg -> calls that take it as a racer
        self.steps = set()     # module addresses stepped by `addi rP, rP, k` (pointer loops)
        self.counters = set()  # registers incremented by `addi r, r, 1`
        self.addrs = set()     # module addresses named by relocations here
        self.members = set()   # base + constant: the other variables of a source file's block
        compared = {}
        alias = {}  # register -> guard register it is the same racer number as
        for o in range(start, end, 4):
            w = word(blob, o)
            if (w >> 26) in (10, 11) and (w & 0xFFFF) == INLINE and not ((w >> 21) & 1):
                reg = (w >> 16) & 31
                if equality_test(blob, o, end, (w >> 23) & 7):
                    continue  # `== 12` / `!= 12`: an item id or a count, not a bound
                self.guards.append((o, reg))
                compared.setdefault(reg, o)
                src = copied_from(blob, start, o, reg)
                if src is not None and src != reg:
                    alias.setdefault(src, reg)
                    compared.setdefault(src, o)
        for reg in self.seeds:
            compared.setdefault(reg, start)
        self.alias = alias
        # Code inside a loop: between a backward branch and its target. `addi rP, rP, k` there steps
        # a pointer; outside a loop it just names base + k (0x81856564: `addi r31, r31, 0x20`).
        loops = []
        for o in range(start, end, 4):
            w = word(blob, o)
            if (w >> 26) == 18 and not (w & 2):
                d = w & 0x03FFFFFC
                d = d - 0x04000000 if d & 0x02000000 else d
            elif (w >> 26) == 16 and not (w & 2):
                d = w & 0xFFFC
                d = d - 0x10000 if d & 0x8000 else d
            else:
                continue
            if d <= 0 and start <= o + d:
                loops.append((o + d, o))
        in_loop = lambda o: any(t <= o <= b for t, b in loops)
        origin = set()  # registers holding a relocation's address itself
        mod = {}      # reg -> table address (module offset)
        racer = {}    # reg -> guard register it came from
        scaled = {}   # reg -> (guard register, stride)
        hi = {}       # reg -> relocation target of a lis
        for o in range(start, end, 4):
            w = word(blob, o)
            op = w >> 26
            rd, ra, rb, imm = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, w & 0xFFFF
            simm = imm - 0x10000 if imm & 0x8000 else imm
            r = relocs.get(o)

            def kill(reg):
                origin.discard(reg)
                mod.pop(reg, None)
                racer.pop(reg, None)
                scaled.pop(reg, None)
                hi.pop(reg, None)

            if op == 15 and ra == 0:                       # lis
                kill(rd)
                if r:
                    hi[rd] = r
            elif op == 14:                                 # addi / li
                if ra != 0 and ra in hi and r:
                    target = r
                    kill(rd)
                    mod[rd] = target
                    origin.add(rd)
                    self.addrs.add(target)
                elif ra != 0 and ra in mod:
                    stepping = rd == ra and in_loop(o)
                    if stepping and simm > 0:
                        self.steps.add(mod[ra])
                    target = mod[ra] + simm
                    from_origin = ra in origin
                    kill(rd)
                    if from_origin:
                        self.members.add(target)  # a variable named as base + constant
                    if not stepping:
                        mod[rd] = target
                elif ra != 0 and rd == ra and simm == 1:
                    self.counters.add(rd)
                    kill(rd)
                else:
                    kill(rd)
            elif op == 21:                                 # rlwinm
                sh, mb, me = rb, (w >> 6) & 31, (w >> 1) & 31
                src = racer.get(rd, rd if rd in compared else None)
                kill(ra)
                if src is not None and sh and me <= 31 - sh:
                    scaled[ra] = (src, 1 << sh)
                elif src is not None and sh == 0:
                    racer[ra] = src                        # a mask (clrlwi) keeps the index
            elif op == 7:                                  # mulli
                src = racer.get(ra, ra if ra in compared else None)
                kill(rd)
                if src is not None and simm > 0:
                    scaled[rd] = (src, simm)
            elif op == 31:
                xo = (w >> 1) & 0x3FF
                if xo == 444 and rd == rb:                 # mr ra, rs
                    if ra != rd:
                        m, rc, sc, h = mod.get(rd), racer.get(rd), scaled.get(rd), hi.get(rd)
                        if rd in compared and rc is None:
                            rc = rd
                        kill(ra)
                        if m is not None:
                            mod[ra] = m
                        if rc is not None:
                            racer[ra] = rc
                        if sc is not None:
                            scaled[ra] = sc
                        if h is not None:
                            hi[ra] = h
                elif xo == 119 and o in UPDATE_INDEX_SITES:  # lbzux: an lbzx, then rA = the address
                    self._access(o, 87, rd, ra, rb, mod, racer, scaled, compared)
                    kill(rd)
                    kill(ra)
                elif xo in XOTHER:
                    for reg in (ra, rb):
                        if reg in scaled:
                            self.unknown[self.canon(scaled[reg][0])].append(o)
                        elif reg in racer or reg in compared:
                            self.unknown[self.canon(racer.get(reg, reg))].append(o)
                    if ra in mod and xo in (55, 119, 183, 247, 311, 375, 439, 567, 631, 695, 759):
                        self.steps.add(mod[ra])  # an update form walks a pointer through a table
                    kill(ra)
                    kill(rd)
                elif xo in XFORM or xo == ADD:
                    self._access(o, xo, rd, ra, rb, mod, racer, scaled, compared)
                    if xo in XLOAD and not (xo in XFLOAT):
                        kill(rd)
                    elif xo == ADD:
                        kill(rd)
                elif xo == 954 and rb == 0:                # extsb ra, rs
                    src = racer.get(rd, rd if rd in compared else None)
                    kill(ra)
                    if src is not None:
                        racer[ra] = src
                elif xo == 467:                            # mtspr: no GPR written (rA/rB hold the SPR)
                    pass
                elif xo in (339, 371):                     # mfspr, mftb: only rD
                    kill(rd)
                else:
                    # other X-form arithmetic/logic writes rA (logic) or rD (arith); drop both
                    kill(ra)
                    kill(rd)
            elif op in (32, 33, 34, 35, 40, 41, 42, 43):  # integer D-form loads
                kill(rd)
            elif op == 18 and (w & 1):                     # bl
                target = calls.get(o)
                if target is None and not (w & 2):          # a call inside the module
                    li = w & 0x03FFFFFC
                    if li & 0x02000000:
                        li -= 0x04000000
                    callee = o + li
                    for reg in range(3, 11):
                        src = racer.get(reg, reg if reg in compared and reg not in mod else None)
                        if src is not None:
                            self.module_calls[self.canon(src)].append((callee, reg))
                if target is not None and target in RACER_TAKERS:
                    for reg in RACER_TAKERS[target]:
                        src = racer.get(reg, reg if reg in compared else None)
                        if src is not None:
                            self.taken[self.canon(src)].append(o)
                for reg in list(set(mod) | set(racer) | set(scaled) | set(hi)):
                    if reg <= 12:
                        kill(reg)
            elif op in (24, 25, 26, 27, 28, 29):           # ori oris xori xoris andi. andis.
                kill(ra)
            elif op in (12, 13, 8):                        # addic addic. subfic
                kill(rd)

    def canon(self, reg):
        return self.alias.get(reg, reg) if reg is not None else None

    def _access(self, o, xo, rd, ra, rb, mod, racer, scaled, compared):
        table_reg = idx_reg = None
        if (ra != 0 or xo == ADD) and ra in mod:
            table_reg, idx_reg = ra, rb
        elif rb in mod:
            table_reg, idx_reg = rb, ra
        src, stride = None, None
        if idx_reg is not None and o not in NOT_RACER_SITES:
            if idx_reg in scaled:
                src, stride = scaled[idx_reg]
            elif idx_reg in racer or idx_reg in compared:
                src, stride = racer.get(idx_reg, idx_reg), 1
        kind = 'add' if xo == ADD else ('xa' if table_reg == ra else 'xb')
        if table_reg is not None and (idx_reg == table_reg or (kind != 'add' and ra == 0)):
            table_reg = None  # base and index the same register, or rA = 0 (the value 0 in a load or store)
        if table_reg is not None:
            self.accesses.append((o, kind, table_reg, idx_reg, mod[table_reg], stride, self.canon(src)))
        else:
            # racer-derived offset on a base we cannot name
            if o in GAME_ARRAY_SITES:
                for reg in (ra, rb):
                    if reg in scaled:
                        self.taken[self.canon(scaled[reg][0])].append(o)
                    elif reg in racer or reg in compared:
                        self.taken[self.canon(racer.get(reg, reg))].append(o)
                return
            for reg in (() if o in NOT_RACER_SITES else (ra, rb)):
                if reg in scaled:
                    self.unknown[self.canon(scaled[reg][0])].append(o)
                elif reg in racer or reg in compared:
                    self.unknown[self.canon(racer.get(reg, reg))].append(o)


def analyse(pul, known):
    blob, code = pul['blob'], pul['code']
    relocs, calls = {}, {}
    for kind, absolute, addr, args in pul['cmds']:
        if absolute:
            continue
        if kind in ('Ha16', 'Lo16', 'Hi16'):
            if kind != 'Lo16':
                relocs.setdefault(addr & ~3, args[0])
            else:
                relocs[addr & ~3] = args[0]
        elif kind == 'Rel24':
            calls[addr & ~3] = args[0]
    targets = set()
    for o in range(0, code - 4, 4):
        w = word(blob, o)
        if (w >> 26) == 18 and (w & 1) and not (w & 2) and o not in calls:
            li = w & 0x03FFFFFC
            if li & 0x02000000:
                li -= 0x04000000
            targets.add(o + li)
    spans_all = list(functions(blob, code, targets))
    funcs = [Func(blob, relocs, calls, s, e) for s, e in spans_all]
    for _ in range(3):  # racer parameters: what callers pass a racer in
        seeds = collections.defaultdict(set)
        for f in funcs:
            for src, lst in f.module_calls.items():
                for callee, reg in lst:
                    seeds[callee].add(reg)
        funcs = [Func(blob, relocs, calls, s, e, set(seeds.get(s, ())) - NOT_RACER_PARAMS.get(s, set()))
                 for s, e in spans_all]
    by_start = {f.start: f for f in funcs}
    # 1. tables: a racer-indexed access names the table and its element size
    strides = collections.defaultdict(collections.Counter)
    for f in funcs:
        for o, kind, treg, ireg, table, stride, src in f.accesses:
            if src is not None and stride:
                strides[table][stride] += 1
    # variable boundaries: what relocations name, and the other tables' starts (fields of element 0
    # and loop pointers inside a table are not boundaries)
    bounds = sorted(set(relocs.values()) | set(strides) | {m for f in funcs for m in f.members})

    strict = sorted(set(relocs.values()) | set(strides))

    def next_bound(t):
        import bisect
        lst = strict if t in OWN_MEMBERS_ONLY else bounds
        i = bisect.bisect_right(lst, t)
        return lst[i] if i < len(lst) else None

    tables, left_out = {}, {}
    capacity = {}  # left-out tables with more than 12 elements: how many they hold
    for table, c in strides.items():
        stride = c.most_common(1)[0][0]
        if len(c) > 1:
            left_out[table] = f'several element sizes {dict(c)}'
        elif MODULE_BASE + table in known:
            left_out[table] = 'already shadowed by a site list'
        elif table < code and table not in INITIALISED_TABLES:
            left_out[table] = 'initialised data'
        else:
            # a [12] table ends where the next variable starts (give or take alignment)
            nb = next_bound(table)
            size = INLINE * stride
            if table in INITIALISED_TABLES:  # bounds checked by hand (a reset loop's pointer steps look like variables)
                tables[table] = stride
                continue
            if nb is not None and nb - table < size:
                left_out[table] = f'next variable at +0x{nb - table:x}, inside 12 elements (0x{size:x})'
            elif nb is not None and nb - table > ((size + 7) & ~7) + 8:
                left_out[table] = f'next variable at +0x{nb - table:x}: more than 12 elements (0x{size:x})'
                capacity[table] = min((nb - table) // stride, RACERS)
            else:
                tables[table] = stride
    spans = sorted((t, t + INLINE * s) for t, s in tables.items())
    for (a0, a1), (b0, b1) in zip(spans, spans[1:]):
        if b0 < a1:
            left_out[a0] = left_out.get(a0, f'overlaps 0x{b0:x}')
            left_out[b0] = left_out.get(b0, f'overlaps 0x{a0:x}')
    for t in list(tables):
        if t in left_out:
            del tables[t]
    # 2. sites: every indexed access to a table (the helpers check base and offset at run time)
    sites = {}
    for f in funcs:
        for o, kind, treg, ireg, table, stride, src in f.accesses:
            if table in tables and (stride is None or stride == tables[table]):
                sites[o] = (kind, table)
    # 3. guards
    shadowed = set(tables) | {k - MODULE_BASE for k in known}
    memo = {}

    def why_unsafe(f, reg, depth=0):
        """(None, limit) when racers 12+ reaching `reg` in f only touch shadowed tables, or tables that
        already hold `limit` racers (Item Fever's 64-racer tables); else (the reason, 0)."""
        key = (f.start, reg)
        if key in memo:
            return memo[key]
        memo[key] = (None, RACERS)  # a cycle: assume safe while it is being decided
        reason, limit = None, RACERS
        uses = [a for a in f.accesses if a[6] == reg]
        big = {a[4] for a in uses if a[4] not in shadowed and capacity.get(a[4], 0) >= BIG_TABLE}
        off = sorted({hex(a[4]) for a in uses if a[4] not in shadowed and a[4] not in big})
        if big:
            limit = min(capacity[t] for t in big)
        if off:
            reason = 'indexes tables not shadowed: ' + ','.join(off)
        elif f.unknown.get(reg):
            reason = 'racer offset on an untracked base at ' + ','.join(hex(u) for u in f.unknown[reg][:3])
        elif depth < 8:
            for callee, arg in f.module_calls.get(reg, []):
                c = by_start.get(callee)
                if c is None:
                    reason = f'passed to 0x{callee:x}, not a known function start'
                    break
                own_guard = [o for o, r in c.guards if r == arg]
                if own_guard and any(o not in widen_set for o in own_guard):
                    continue  # the callee keeps racers 12+ out itself
                sub, sub_limit = why_unsafe(c, arg, depth + 1)
                if sub:
                    reason = f'via 0x{callee:x}: {sub}'
                    break
                limit = min(limit, sub_limit)
        memo[key] = (reason, 0 if reason else limit)
        return memo[key]

    widen_set = set()
    widen, keep = {}, []
    for f in funcs:
        pointer_loop = bool(f.steps & set(tables)) or any(
            t <= s < t + INLINE * tables[t] for s in f.steps for t in tables)
        for o, reg in f.guards:
            uses = [a for a in f.accesses if a[6] == reg]
            taken = f.taken.get(reg, [])
            passed = f.module_calls.get(reg, [])
            if not uses and not taken and not passed and o not in FORCE_RAISE:
                keep.append((o, f.start, 'no racer use found'))
                continue
            if o in KEEP_AT_12:
                keep.append((o, f.start, KEEP_AT_12[o]))
                continue
            if pointer_loop and reg in f.counters and o not in LOOP_COUNTER_OK:
                keep.append((o, f.start, 'loop counter of a pointer-stepping loop'))
                continue
            reason, limit = why_unsafe(f, reg)
            if not reason and not uses and not taken and o not in PASSED_ON_SAFE and o not in FORCE_RAISE:
                reason = 'only passed on to Item Fever functions (no table or racer function of its own)'
            if reason:
                keep.append((o, f.start, reason))
            else:
                if o in NOT_THE_BIG_TABLE:
                    limit = RACERS
                limit = min(limit, RAISE_LIMIT.get(o, RACERS)) if limit < RACERS else RAISE_LIMIT.get(o, RACERS)
                widen[o] = (f.start, len(uses), len(taken), limit)
                widen_set.add(o)
    return tables, left_out, sites, widen, keep


def known_tables(path, profile):
    """Tables the site list already shadows by hand (the generated block is not counted)."""
    known = set()
    inside = False
    for line in open(path, encoding='utf-8'):
        if line.startswith('# BEGIN generated by scripts/mkw100/pack_racer_tables.py'):
            inside = True
        elif line.startswith('# END generated by scripts/mkw100/pack_racer_tables.py'):
            inside = False
        if inside:
            continue
        f = line.split('#')[0].split()
        if len(f) >= 6 and f[2] == 'index' and f'profile={profile}' in line:
            known.add(int(f[4], 16))
    return known


def known_addresses(path, profile):
    out = set()
    inside = False
    for line in open(path, encoding='utf-8'):
        if line.startswith('# BEGIN generated by scripts/mkw100/pack_racer_tables.py'):
            inside = True
        elif line.startswith('# END generated by scripts/mkw100/pack_racer_tables.py'):
            inside = False
        elif not inside:
            f = line.split('#')[0].split()
            if f and (f'profile={profile}' in line or not any(x.startswith('profile=') for x in f)):
                out.add(int(f[0], 16))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('pul')
    ap.add_argument('--profile', default='item-fever')
    ap.add_argument('--sites', default='projects/mkwii/mkw100/array-sites.txt')
    ap.add_argument('--shadow', default='0x82E00000')
    ap.add_argument('--shadow-size', default='0x100000')
    ap.add_argument('--write-sites', action='store_true')
    ap.add_argument('--write-tables')
    ap.add_argument('--report')
    ap.add_argument('--guards', help='N:M: raise only these raised compares (sorted by address); for bisecting')
    a = ap.parse_args()
    pul = parse_pul(a.pul)
    tables, left_out, sites, widen, keep = analyse(pul, known_tables(a.sites, a.profile))
    taken_sites = known_addresses(a.sites, a.profile)
    # shadows: elements 12..254 of each table, 4-byte aligned, in table order
    shadow, limit = int(a.shadow, 16), int(a.shadow, 16) + int(a.shadow_size, 16)
    shadows = {}
    for t in sorted(tables):
        shadows[t] = shadow
        shadow += ((RACERS - INLINE) * tables[t] + 3) & ~3
    if shadow > limit:
        sys.exit(f'shadows need 0x{shadow - int(a.shadow, 16):x} bytes, more than {a.shadow_size}')
    lines = []
    clash = 0
    for o in sorted(sites):
        kind, t = sites[o]
        if MODULE_BASE + o in taken_sites:
            clash += 1
            continue
        k = {'xa': 'index', 'xb': 'indexb', 'add': 'indexadd'}[kind]
        lines.append(f'0x{MODULE_BASE + o:08X}  0  {k}  {tables[t]}  0x{MODULE_BASE + t:08X}  '
                     f'0x{shadows[t]:08X}  profile={a.profile}')
    raised = sorted(widen)
    if a.guards:
        n, m = (int(x) if x else None for x in a.guards.split(':'))
        raised = raised[n:m]
    for o in raised:
        if MODULE_BASE + o in taken_sites:
            continue
        limit = widen[o][3]
        note = '' if limit >= RACERS else f' (its tables hold {limit} racers)'
        lines.append(f'0x{MODULE_BASE + o:08X}  0  cmpimm  {limit}  0x0  profile={a.profile}  '
                     f'# racer < 12 in 0x{MODULE_BASE + widen[o][0]:08X}{note}')
    report = [
        f'{len(tables)} tables shadowed ({shadow - int(a.shadow, 16):#x} bytes from {a.shadow}), '
        f'{len(left_out)} left out, {len(sites)} access sites ({clash} already listed), '
        f'{len(widen)} compares raised ({sum(1 for v in widen.values() if v[3] < RACERS)} of them below 255), {len(keep)} kept at 12',
    ]
    report += [f'table 0x{MODULE_BASE + t:08X} x{tables[t]} shadow 0x{shadows[t]:08X}' for t in sorted(tables)]
    report += [f'left out 0x{MODULE_BASE + t:08X}: {why}' for t, why in sorted(left_out.items())]
    report += [f'kept 0x{MODULE_BASE + o:08X} (in 0x{MODULE_BASE + f:08X}): {why}' for o, f, why in sorted(keep)]
    print(report[0])
    if a.report:
        open(a.report, 'w', encoding='utf-8').write('\n'.join(report) + '\n')
    if a.write_sites:
        text = open(a.sites, encoding='utf-8').read()
        begin, end = BEGIN.format(profile=a.profile), END.format(profile=a.profile)
        block = '\n'.join([begin] + lines + [end]) + '\n'
        if begin in text:
            pre, rest = text.split(begin, 1)
            post = rest.split(end, 1)[1].lstrip('\n')
            text = pre + block + post
        else:
            text = text.rstrip('\n') + '\n\n' + block
        open(a.sites, 'w', encoding='utf-8', newline='\n').write(text)
    if a.write_tables:
        out = [f'// Generated by scripts/mkw100/pack_racer_tables.py (profile {a.profile}): do not edit.',
               '// { table, element size, shadow of elements 12..254 }']
        out += [f'{{0x{MODULE_BASE + t:08X}, {tables[t]}, 0x{shadows[t]:08X}}},' for t in sorted(tables)]
        open(a.write_tables, 'w', encoding='utf-8', newline='\n').write('\n'.join(out) + '\n')


if __name__ == '__main__':
    main()
