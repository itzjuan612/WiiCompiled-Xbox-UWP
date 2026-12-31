"""Where two MKW100_TEST_KART_SUMS files (runtime/src/hle/kart_sums.cpp) part: python kart_sums_diff.py A B [rows] [slots to leave out, hex]"""
import struct
import sys

SLOTS = 40  # 24, 25: the physics, 26 (+68) up: the CPU driver


def rows(name):
    with open(name, 'rb') as f:
        while len(head := f.read(16)) == 16:
            magic, frame, phase, count = struct.unpack('<4I', head)
            assert magic == 0x4B53554D, 'not such a file'
            data = f.read(4 * SLOTS * count)
            if len(data) < 4 * SLOTS * count:
                return
            yield (frame, phase, count), struct.unpack('<%dI' % (SLOTS * count), data)


shown = 0
rows_shown = int(sys.argv[3]) if len(sys.argv) > 3 else 6
skip = {int(x, 16) // 4 for x in sys.argv[4:]}
noise = None  # what differs from the start: not a result of the loops
seen = set()
for (ka, a), (kb, b) in zip(rows(sys.argv[1]), rows(sys.argv[2])):
    assert ka == kb, (ka, kb)
    if noise is None:
        noise = {i for i, (x, y) in enumerate(zip(a, b)) if x != y}
        print('%d of %d objects differ at the start and are left out: %s' % (len(noise), len(a), sorted({'+%X' % (4 * (i % SLOTS)) for i in noise})))
    if a == b:
        continue
    karts = {}
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y and i % SLOTS not in skip and i not in noise and i not in seen:
            seen.add(i)
            karts.setdefault(i // SLOTS, []).append('+%X' % (4 * (i % SLOTS)))
    if not karts:
        continue
    print('frame %d, loop %d: %d more karts differ: %s' % (ka[0], ka[1], len(karts), '; '.join('%d (%s)' % (k, ' '.join(v)) for k, v in list(karts.items())[:6])))
    shown += 1
    if shown == rows_shown:
        break
print('same' if not shown else '')
