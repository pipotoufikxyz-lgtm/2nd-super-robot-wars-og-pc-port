"""Decode the live command ring around a fragment program: python fifo.py <fp hex> <words before> <words>"""
import struct, sys, time
from vmread import VM

v = VM()
b, n = int(sys.argv[2]), int(sys.argv[3])
pat = struct.pack(">2I", 0x000408E4, int(sys.argv[1], 16))
RING, SIZE = 0x0F800000, 0x40000
for _ in range(400):
    q = b"".join(v.raw(v.base + RING + o, 0x1000) or b"\0" * 0x1000 for o in range(0, SIZE, 0x1000))
    p = q.find(pat, b * 4)
    if p > 0:
        break
    time.sleep(.003)
else:
    sys.exit("fragment program not found in the ring")
c = RING + p
d = struct.unpack(">%dI" % n, q[p - b * 4:p - b * 4 + n * 4])
NAMES = {0x8E4: "FP", 0x1808: "BEGIN_END", 0x1814: "DRAW_ARR", 0x1824: "DRAW_IDX", 0x181C: "IDX_ADDR",
         0x1710: "VTX_CACHE_INV", 0x1FD8: "TEX_CACHE", 0x220: "SURF", 0x210: "SURF_OFF", 0x1D60: "FPCTL"}


def step(i):
    """Next word index, or None when this is not a command."""
    w = d[i]
    if w == 0:
        return i + 1
    if (w & 0xA0030003) == 0 or (w & 0xE0030003) == 0x40000000:
        return i + 1 + ((w >> 18) & 0x7FF)
    if (w & 0xE0000003) == 0x20000000 or (w & 3) in (1, 2):
        return i + 1
    return None


start = None
for s in range(b):   # the first word from which decoding lands exactly on the FP command
    i = s
    while i is not None and i < b:
        i = step(i)
    if i == b:
        start = s
        break
print("ring", hex(c), "sync", start)
i = start if start is not None else b
while i < n:
    w = d[i]
    j = step(i)
    if j is None:
        print("%08X ?? %08X" % (c + (i - b) * 4, w))
        break
    if w and (w & 0xA0030003) == 0 or (w & 0xE0030003) == 0x40000000:
        m, k = w & 0xFFFC, (w >> 18) & 0x7FF
        t = NAMES.get(m, "")
        if 0x1A00 <= m < 0x1C00:
            t = "TEX%d+%02X" % ((m - 0x1A00) // 32, (m - 0x1A00) % 32)
        elif 0x1840 <= m < 0x1880:
            t = "TEXC3_%d" % ((m - 0x1840) // 4)
        print("%08X %04X %-14s %d  %s" % (c + (i - b) * 4, m, t, k, " ".join("%08X" % x for x in d[i + 1:i + 1 + min(k, 20)])))
    elif w:
        print("%08X JUMP/CALL/RET %08X" % (c + (i - b) * 4, w))
    i = j
