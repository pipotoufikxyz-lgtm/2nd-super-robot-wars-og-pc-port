"""python story.py <tag> <first frame number> [n]: n pictures spread over the run since that frame -> logs/<tag>/story.png"""
import glob, sys, re
from PIL import Image, ImageDraw
t, a, n = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]) if len(sys.argv) > 3 else 12
q = {}
for f in glob.glob("logs/%s/frame_*.*" % t):
    k = int(re.search(r"frame_(\d+)", f).group(1))
    if k >= a: q[k] = f
ks = sorted(q)[:-1]
pick = [ks[i * (len(ks) - 1) // max(1, n - 1)] for i in range(min(n, len(ks)))]
c = 3 if n <= 9 else 4
W = Image.new("RGB", (c * 480, (len(pick) + c - 1) // c * 270)); d = ImageDraw.Draw(W)
for i, k in enumerate(pick):
    try: W.paste(Image.open(q[k]).convert("RGB").resize((480, 270)), (i % c * 480, i // c * 270))
    except OSError: pass
    d.text((i % c * 480 + 3, i // c * 270 + 2), str(k), fill=(255, 255, 0))
W.save("logs/%s/story.png" % t); print("frames", ks[0], "to", ks[-1])
