"""sound_check.py <file.f32> <from s> <to s> [out.wav]: per-second levels, clipping, gaps and jumps in a recording (float32 stereo 48 kHz)"""
import sys, wave
import numpy as np
f, a, b = sys.argv[1], float(sys.argv[2]), float(sys.argv[3])
r = 48000
x = np.fromfile(f, dtype='<f4', offset=int(a * r) * 8, count=int((b - a) * r) * 2).reshape(-1, 2)
print(f'{len(x)/r:.1f} s, peak L {abs(x[:,0]).max():.3f} R {abs(x[:,1]).max():.3f}, bad values {int((~np.isfinite(x)).sum())}')
over = (abs(x) >= 0.999).any(1)
runs = np.diff(np.flatnonzero(np.diff(np.r_[0, over.astype(int), 0])))[::2]
print(f'samples at or over full scale: {int(over.sum())} in {len(runs)} runs, longest {runs.max() if len(runs) else 0} samples')
z = (x == 0).all(1)
e = np.flatnonzero(np.diff(np.r_[0, z.astype(int), 0]))
g = [(s, t - s) for s, t in zip(e[::2], e[1::2]) if t - s >= 48]
print(f'exact-silence gaps of 1 ms or more: {len(g)}')
for s, n in g[:30]: print(f'   at {a+s/r:.3f} s, {n/48:.1f} ms')
# a gap or repeat at a 256-sample block edge shows as larger jumps there than elsewhere
d = abs(np.diff(x, axis=0)).max(1)
m = [d[k::256].mean() for k in range(256)]
print(f'mean step per position in 256-sample block: median {np.median(m):.5f}, largest {max(m):.5f} at {int(np.argmax(m))}')
q = x[:len(x)//256*256].reshape(-1, 512)
print(f'blocks identical to the one before (not silent): {int(((q[1:] == q[:-1]).all(1) & (q[1:] != 0).any(1)).sum())}')
print('rms by second:', ' '.join(f'{np.sqrt((x[i:i+r]**2).mean()):.3f}' for i in range(0, len(x) - r + 1, r)))
if len(sys.argv) > 4:
    w = wave.open(sys.argv[4], 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(r)
    w.writeframes((np.clip(x, -1, 1) * 32767).astype('<i2').tobytes()); w.close()
