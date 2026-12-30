"""ports_check.py <prefix> <from block> [to block]: the recordings of AUDIO_WAV_PORTS, port by port: missing blocks, jumps at block edges, levels per channel"""
import sys, os
import numpy as np
pre, a = sys.argv[1], int(sys.argv[2])
b = int(sys.argv[3]) if len(sys.argv) > 3 else 1 << 60
for p in range(8):
    if not os.path.exists(pre + str(p)): continue
    nch = int(np.fromfile(pre + str(p), dtype='<u4', count=2)[1])
    rec = np.dtype([('n', '<u4'), ('ch', '<u4'), ('ready', '<u4'), ('z', '<u4'), ('x', '>f4', (256, nch))])
    r = np.memmap(pre + str(p), dtype=rec, mode='r', shape=os.path.getsize(pre + str(p)) // rec.itemsize)
    r = r[(r['n'] >= a) & (r['n'] < b)]
    if not len(r): print(f'port {p}: no blocks here'); continue
    x = np.array(r['x'], dtype='f4'); n = r['n']
    empty = ~(x != 0).any((1, 2))
    hole = empty.copy(); hole[0] = False; hole[1:] &= ~empty[:-1]
    print(f'port {p}: {len(r)} blocks, not ready {int((r["ready"] == 0).sum())}, empty {int(empty.sum())}, empty right after sound {int(hole.sum())}')
    print('   peak per channel:', np.round(abs(x).max((0, 1)), 3))
    f = x.reshape(-1, nch)
    d = abs(np.diff(f, axis=0)).max(1)
    d = np.append(d, 0).reshape(-1, 256)
    near = d[:, 200:255].mean(1)
    bad = np.flatnonzero(d[:, 255] > 4 * near + 4e-4)
    ctl = int((d[:, 127] > 4 * d[:, 72:127].mean(1) + 4e-4).sum())
    e = [int(k) for k in bad]
    by_hole = sum(empty[k] or (k + 1 < len(empty) and empty[k + 1]) for k in e)
    print(f'   jumps at block edges {len(e)} (of them beside an empty block {by_hole}), same test in mid-block {ctl}')
    print('   first:', [int(n[k]) for k in e[:24]])
