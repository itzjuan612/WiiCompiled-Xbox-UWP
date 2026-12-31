#!/usr/bin/env python3
"""Names the [kart-trace] lines of an MKW100_ACCESS_TRACE build (runtime/src/kart_access_trace.cpp).

usage: kart_trace_report.py LOG EXE [--nm llvm-nm] [--map projects/mkwii/MAP.txt] [--top 60]

Per loop (sub: Kart::Player::UpdateKartSub, physics: Kart::Player::Update2) and kind of conflict, the game
functions that touch what another kart touched in the same loop, with their callers. RAW is a real dependency
between karts, WAR and WW alone are memory every thread needs its own copy of.
"""
import argparse, collections, os, re, sys
sys.path.insert(0, os.path.dirname(__file__))
import profile_report as pr
import bisect

HEAD = re.compile(r'\[kart-trace\] frames (\d+) karts (\d+) (.*)')
LINE = re.compile(r'\[kart-trace\] phase (\d) (\w+) count (\d+) pairs (\d+)(\+?) addresses ([0-9a-f]+)\.\.([0-9a-f]+) pc((?: [0-9a-f]+)+)')
PHASES = ('sub', 'physics')
MEANS = {'RAW': 'reads what an earlier kart wrote (order matters)', 'WAR': 'writes what an earlier kart read',
         'WW': 'writes what an earlier kart wrote'}


class Names:
    def __init__(self, exe, nm, mapfile):
        self.addrs, self.names = pr.load_nm(exe, nm)
        self.map = pr.load_map(mapfile)
        self.keys = sorted(self.map)

    def guest(self, pc):
        """The game function at a host address, or None for the runtime's own code."""
        i = bisect.bisect_right(self.addrs, pc) - 1
        g = pr.GUEST.search(self.names[i]) if i >= 0 else None
        if not g:
            return None
        a = int(g.group(1), 16)
        k = bisect.bisect_right(self.keys, a) - 1
        name = self.map.get(a) or (self.map[self.keys[k]] + '+?' if k >= 0 and a - self.keys[k] < 0x2000 else '')
        return '%08X %s' % (a, name.split('(')[0])

    def host(self, pc):
        i = bisect.bisect_right(self.addrs, pc) - 1
        return self.names[i][:60] if i >= 0 else '?'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log'); ap.add_argument('exe')
    ap.add_argument('--nm', default='llvm-nm')
    ap.add_argument('--map', default=os.path.join(os.path.dirname(__file__), '../../projects/mkwii/MAP.txt'))
    ap.add_argument('--top', type=int, default=60)
    a = ap.parse_args()
    names = Names(a.exe, a.nm, a.map)
    groups = collections.defaultdict(lambda: [0, 0, 0xFFFFFFFF, 0, False])
    frames = karts = 0
    for line in open(a.log, errors='replace'):
        if m := HEAD.search(line):
            frames, karts = int(m[1]), int(m[2])
            print('%d frames, %d karts, %s' % (frames, karts, m[3]))
        elif m := LINE.search(line):
            pcs = [int(x, 16) for x in m[8].split() if int(x, 16)]
            chain = []  # innermost first; the same function twice in a row is one
            for pc in pcs:
                # a return address: the call before it is what counts
                if (n := names.guest(pc - 1)) and (not chain or chain[-1] != n):
                    chain.append(n)
            key = (int(m[1]), m[2], ' <- '.join(chain[:3]) or names.host(pcs[0] - 1) if pcs else '?')
            g = groups[key]
            g[0] += int(m[3]); g[1] = max(g[1], int(m[4])); g[2] = min(g[2], int(m[6], 16)); g[3] = max(g[3], int(m[7], 16)); g[4] |= bool(m[5])
    if not frames:
        sys.exit('no [kart-trace] lines in ' + a.log)
    for phase, pname in enumerate(PHASES):
        for kind in ('RAW', 'WAR', 'WW'):
            rows = sorted(((v, k[2]) for k, v in groups.items() if k[:2] == (phase, kind)), key=lambda r: -r[0][0])
            total = sum(v[0] for v, _ in rows)
            print('\n== %s, %s: %s; %d accesses a frame, %d places' % (pname, kind, MEANS[kind], round(total / frames), len(rows)))
            for (count, pairs, lo, hi, more), chain in rows[:a.top]:
                where = '%08X' % lo if hi - lo < 4 else '%08X..%08X' % (lo, hi)
                print('%9.1f a frame, %5d%s pairs, %s  %s' % (count / frames, pairs, '+' if more else ' ', where, chain))
            if len(rows) > a.top:
                print('  ... and %d more' % (len(rows) - a.top))


if __name__ == '__main__':
    main()
