"""Words that differ in two MKW100_TEST_KART_RAW files and are not an address in both: python kart_raw_diff.py A B"""
import sys, struct, collections
S, W = 40, 165
with open(sys.argv[1], 'rb') as fa, open(sys.argv[2], 'rb') as fb:
    while len(h := fa.read(16)) == 16:
        fb.read(16); _, f, p, c = struct.unpack('<4I', h); n = 0; shift = collections.Counter(); out = []
        for k in range(c):
            x, y = fa.read(4 * S * W), fb.read(4 * S * W)
            if x == y: continue
            for s in range(S):
                o = 4 * W * s + 4; u, v = x[o:o + 656], y[o:o + 656]
                if u == v: continue
                at = struct.unpack_from('<I', x, o - 4)[0], struct.unpack_from('<I', y, o - 4)[0]
                for w, (i, j) in enumerate(zip(struct.unpack('>164I', u), struct.unpack('>164I', v))):
                    if i == j: continue
                    n += 1
                    if 0x80000000 <= i < 0xF0000000 and 0x80000000 <= j < 0xF0000000: shift[j - i] += 1
                    else: out.append((k, s, w, i, j, at))
        print('frame %d loop %d: %d words differ, %d are not addresses, in %d objects; address shifts %s' % (f, p, n, len(out), len({o[:2] for o in out}), shift.most_common(6)))
        for k, s, w, i, j, at in out[:50]: print('  kart %d object +%X (%08X %08X) word +%X: %08X %08X' % (k, 4 * s, *at, 4 * w, i, j))
