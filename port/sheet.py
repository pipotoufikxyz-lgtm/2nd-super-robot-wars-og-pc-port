"""Contact sheet of a run: python sheet.py <tag> [count] [first] [last]  -> logs/<tag>/sheet.png
Each picture carries its frame number."""
import glob, os, re, sys
from PIL import Image, ImageDraw
os.chdir(os.path.dirname(os.path.abspath(__file__)))
tag = sys.argv[1]
count = int(sys.argv[2]) if len(sys.argv) > 2 else 24
num = lambda f: int(re.findall(r"(\d+)\.png$", f)[0])
fs = sorted(glob.glob(f"logs/{tag}/frame_*.png"), key=num)
lo = int(sys.argv[3]) if len(sys.argv) > 3 else 0
hi = int(sys.argv[4]) if len(sys.argv) > 4 else 10**9
fs = [f for f in fs if lo <= num(f) <= hi]
n = min(count, len(fs))
pick = [fs[i * (len(fs) - 1) // max(1, n - 1)] for i in range(n)]
W, H, C = 384, 216, 5
out = Image.new("RGB", (W * C, H * ((n + C - 1) // C)))
d = ImageDraw.Draw(out)
for i, f in enumerate(pick):
    x, y = i % C * W, i // C * H
    out.paste(Image.open(f).convert("RGB").resize((W, H)), (x, y))
    d.rectangle((x, y, x + 34, y + 12), fill=(0, 0, 0))
    d.text((x + 3, y), str(num(f)), fill=(255, 255, 0))
out.save(f"logs/{tag}/sheet.png")
print(len(fs), "frames,", n, "shown")
