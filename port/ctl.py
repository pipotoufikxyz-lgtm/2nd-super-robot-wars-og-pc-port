"""Steer a running test: python ctl.py <tag> [-n pictures] key ...
Keys: U D L R = directions, O = confirm (circle), X = back, T = triangle, Q = square, S = start, E = select, L1 R1, w<sec> = wait,
cap = capture this frame's draws, quit = stop the game.
Pictures so far become png; the last n go to logs/<tag>/now.png."""
import glob, os, sys, time
from PIL import Image, ImageDraw
K = dict(U=0x10, R=0x20, D=0x40, L=0x80, E=1, S=8, T=0x1000, O=0x2000, X=0x4000, Q=0x8000, L1=0x400, R1=0x800)
tag, a, n = sys.argv[1], sys.argv[2:], 4
if a[:1] == ["-n"]:
    n = int(a[1]); a = a[2:]
d = "logs/%s/" % tag
for x in a:
    if x[0] == "w":
        time.sleep(float(x[1:])); continue
    if x == "cap":
        open(d + "cap.go", "w").close(); time.sleep(1); continue
    if x == "quit":  # stop the port of this folder
        os.system('powershell -NoProfile -Command "Get-Process srwog2* | ? { $_.Path -like \'*srwog2-recomp\\port\\game*\' } | Stop-Process -Force"'); continue
    t = d + "pad.tmp"
    open(t, "w").write("0x%04X 6\n" % K[x])
    for _ in range(50):
        try: os.replace(t, d + "pad.txt"); break
        except OSError: time.sleep(.02)
    time.sleep(.7)
b = sorted(glob.glob(d + "frame_*.bmp"))
for f in b[:-1]:
    try: Image.open(f).save(f[:-3] + "png"); os.remove(f)
    except OSError:  # still being written
        if os.path.exists(f[:-3] + "png"): os.remove(f[:-3] + "png")
p = sorted(glob.glob(d + "frame_*.png"))[-n:]
c = 2 if n > 1 else 1
W = Image.new("RGB", (c * 800, (len(p) + c - 1) // c * 450)); r = ImageDraw.Draw(W)
for i, f in enumerate(p):
    W.paste(Image.open(f).resize((800, 450)), (i % c * 800, i // c * 450))
    r.text((i % c * 800 + 4, i // c * 450 + 3), "%s %s" % (f[-13:-4], time.strftime("%H:%M:%S")), fill=(255, 255, 0))
W.save(d + "now.png")
print(p[-1] if p else "no pictures")
