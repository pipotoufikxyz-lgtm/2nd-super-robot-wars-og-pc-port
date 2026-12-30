"""Several hidden runs at once, same buttons: python par.py <seconds> <pad> tag=NAME=VALUE ..."""
import subprocess, sys
p = []
for a in sys.argv[3:]:
    t, s = a.split("=", 1)
    p.append(subprocess.Popen([sys.executable, "run.py", "--tag", t, "--time", sys.argv[1], "--every", "60", "--dumps", "3000", "--pad", sys.argv[2], "--set", s]))
for x in p: x.wait()
