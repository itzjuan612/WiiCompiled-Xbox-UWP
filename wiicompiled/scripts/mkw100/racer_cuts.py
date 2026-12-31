#!/usr/bin/env python3
"""List the places that cut a racer number the game has read whole (docs/mkw100/racers-1024.md).

Past 255 racers the `wbyte` loads of array-sites.txt give the whole racer id, place or count. An `rlwinm`
byte extract, `andi. 0xFF` or `extsb` after it makes 256, 512, ... into 0: racer 256's boost panel drew its
flames on racer 0, and its fall showed Lakitu on racer 0's screen. Traces only find the sites a test race
reaches; this follows the values through the code instead: registers, moves, direct calls and returns.
Not followed: calls through tables, values kept on the stack or in objects.

  python scripts/mkw100/racer_cuts.py --dol Assets/main.dol --rel Assets/StaticR.rel \
      --map projects/mkwii/MAP.txt --sites projects/mkwii/mkw100/array-sites.txt

Prints a `wtrunc` line for each cut that is neither listed nor in LEAVE. Look at each before adding it: a
wider number must not index a table of fixed size or be packed into bits. `extsb` sites need `sbyte`.
"""
import argparse
import bisect
import collections
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import limit_scan  # noqa: E402
import slot_sites as ss  # noqa: E402

# Looked at on 29.12.2026 and left as they are.
LEAVE = {
    0x805189B8,  # table of start positions, indexed by the place on the grid
    0x80584580, 0x805845A8, 0x8058C35C, 0x8058C388, 0x80579ADC, 0x8086F49C, 0x8087018C, 0x80870364,  # battle
    0x8079C6F8, 0x8058CB04, 0x8058CD6C,  # online records
    0x806DF4C8, 0x806DF4E8,  # Objects::TruckChimSmk: 256 effects; later racers make none (cc200.cpp)
    0x8058D47C,  # a bit in the 32-bit mask of who was hit
    0x805AD150, 0x805AD154,  # arrays inside the race camera
    0x80711600,  # sound: the smallest place of the players on screens
}

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
for name in ("--dol", "--rel", "--map", "--sites"):
    ap.add_argument(name, type=Path, required=True)
args = ap.parse_args()
code = {}
for base, blob in limit_scan.dol_text_sections(args.dol.read_bytes()) + ss.relocated_rel_text(
        args.rel.read_bytes(), limit_scan.REL_LOAD_ADDRESS, set()):
    for o in range(0, len(blob) - 3, 4):
        code[base + o] = struct.unpack_from(">I", blob, o)[0]
sites = {}
for line in args.sites.read_text().splitlines():
    p = line.split("#")[0].split()
    if len(p) >= 3 and p[0].startswith("0x"):
        sites[int(p[0], 16)] = p[2]
names = {}
for line in args.map.read_text().splitlines():
    p = line.split()
    if len(p) >= 2 and len(p[0]) == 8:
        names[int(p[0], 16)] = p[1]
starts = ss.load_starts(args.map) & set(code)
# functions the map does not name: whatever is called
starts |= {t for a, w in code.items() if w >> 26 == 18 and w & 1 and (t := ss.call_target(a, w)) in code}
SL = sorted(starts)


def end(a):
    i = bisect.bisect_right(SL, a)
    return SL[i] if i < len(SL) else a + 0x4000


def sx(v, b):
    return v - (1 << b) if v >> (b - 1) & 1 else v
def cut(w):
    op=w>>26
    if op==21:
        sh,mb,me=(w>>11)&31,(w>>6)&31,(w>>1)&31
        if sh<=4 and mb==24-sh and me==31-sh: return sh
    if op==28 and w&0xFFFF==0xFF: return 0
    if op==31 and (w>>1)&0x3FF==954: return -1
    return None
def dest(w):
    op=w>>26
    if op in(7,8,12,13,14,15,32,33,34,35,40,41,42,43): return {(w>>21)&31}|({(w>>16)&31} if op in(33,35,41,43) else set())
    if op in(37,39,45): return {(w>>16)&31}
    if op==46: return set(range((w>>21)&31,32))
    if op in(20,21,23,24,25,26,27,28,29): return {(w>>16)&31}
    if op==31:
        x=(w>>1)&0x3FF
        if x in(24,26,28,60,124,284,316,412,444,476,536,792,824,922,954): return {(w>>16)&31}
        if x in(0,32,4,144,146,467,598,86,54,470,982,1014,151,183,215,247,407,439,662,918,150): return {(w>>16)&31} if x in(183,247,439) else set()
        return {(w>>21)&31}
    return set()
parm=collections.defaultdict(set); ret=set(); found={}; stores={}; work=set(SL); callers=collections.defaultdict(set)
def run(f):
    e=end(f); st={f:frozenset(parm[f])}; q=[f]; out=False; new=[]
    while q:
        a=q.pop(); t=set(st[a])
        while True:
            w=code.get(a)
            if w is None: break
            op=w>>26; nxt=[a+4]
            s=(w>>21)&31; ra=(w>>16)&31; rb=(w>>11)&31
            if op==18 or op==16:
                d=sx(w&0x3FFFFFC,26) if op==18 else sx(w&0xFFFC,16)
                tgt=d if w&2 else a+d
                if w&1 and 0x800214D4<=tgt<0x80021604: pass
                elif w&1:
                    if tgt in starts:
                        callers[tgt].add(f); p={r for r in t if 3<=r<=10}
                        if not p<=parm[tgt]: parm[tgt]|=p; new.append(tgt)
                    t={r for r in t if r>=13}
                    if tgt in ret: t.add(3)
                else:
                    if f<=tgt<e: nxt=[tgt]+([a+4] if op==16 else [])
                    else:
                        if tgt in starts:
                            callers[tgt].add(f); p={r for r in t if 3<=r<=10}
                            if not p<=parm[tgt]: parm[tgt]|=p; new.append(tgt)
                            if tgt in ret: out=True
                        nxt=[a+4] if op==16 else []
            elif op==19 and (w>>1)&0x3FF in(16,528):
                if w&1: t={r for r in t if r>=13}
                else:
                    if (w>>1)&0x3FF==16 and 3 in t: out=True
                    nxt=[a+4] if (s&0x14)!=0x14 else []
            else:
                k=cut(w); isT=s in t
                if k is not None and isT:
                    if a not in sites: found.setdefault(a,(f,k))
                    t.discard(ra)
                    if k<=0: t.add(ra)
                elif op==31 and (w>>1)&0x3FF==444 and s==rb:
                    if isT: t.add(ra)
                    else: t.discard(ra)
                elif op==24 and w&0xFFFF==0:
                    if isT: t.add(ra)
                    else: t.discard(ra)
                else:
                    if (op in(38,39) or op==31 and (w>>1)&0x3FF in(215,247)) and isT and a not in sites: stores[a]=f
                    t-=dest(w)
                    if (op in(34,35) or op==31 and (w>>1)&0x3FF in(87,119)) and sites.get(a)=='wbyte': t.add(s)
            go=[]
            for n in nxt:
                old=st.get(n)
                nw=frozenset(t) if old is None else old|t
                if old is None or nw!=old: st[n]=nw; go.append(n)
            if not go: break
            a=go[0]; t=set(st[a]); q+=go[1:]
    if out and f not in ret: ret.add(f); new+=list(callers[f])
    return new
while work:
    work.update(run(work.pop()))
new = [a for a in sorted(found) if a not in LEAVE]
for a in new:
    f, k = found[a]
    print(f"0x{a:08X}  0  {'sbyte' if k < 0 else 'wtrunc'}  0  0x0  # racer id read wide, cut again; {names.get(f, hex(f))}")
print(f"{len(new)} cuts not listed, {len(found) - len(new)} left on purpose", file=sys.stderr)
