"""build.py [out.exe]: build "OG2 Launcher.exe" with the C# compiler that is part of Windows.

The launcher carries the source of this repository (the committed state of port/) and nothing from the game.
"""
import json, os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
OUT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, "OG2 Launcher.exe")
NET = os.path.join(os.environ["SystemRoot"], "Microsoft.NET", "Framework64", "v4.0.30319")
# seconds each step took on a Ryzen 7 5700X; only their proportions matter, for the progress figure
TIMES = {"tools": 60, "copy": 20, "decrypt": 40, "translate": 320, "generate": 110, "build": 1200, "finish": 10}

with tempfile.TemporaryDirectory() as t:
    src = os.path.join(t, "source.zip"); cs = os.path.join(t, "Launcher.cs")
    subprocess.run(["git", "-C", ROOT, "archive", "--format=zip", "-9", "-o", src, "HEAD", "port"], check=True)
    code = open(os.path.join(HERE, "Launcher.cs"), encoding="utf-8").read()
    for k, v in TIMES.items():
        code = code.replace("@%s@" % k, str(v))
    open(cs, "w", encoding="utf-8-sig").write(code)
    refs = ["PresentationFramework", "PresentationCore", "WindowsBase"]
    subprocess.run([os.path.join(NET, "csc.exe"), "/nologo", "/target:winexe", "/platform:x64", "/optimize+", "/codepage:65001", "/out:" + OUT,
                    "/win32icon:" + os.path.join(HERE, "icon.ico"), "/win32manifest:" + os.path.join(HERE, "app.manifest"),
                    "/resource:%s,source.zip" % src, "/resource:%s,Main.xaml" % os.path.join(HERE, "Main.xaml"), "/resource:%s,icon.ico" % os.path.join(HERE, "icon.ico"),
                    "/r:System.Xaml.dll", "/r:System.IO.Compression.dll", "/r:System.IO.Compression.FileSystem.dll",
                    *["/r:" + os.path.join(NET, "WPF", r + ".dll") for r in refs], cs], check=True)
print("built", OUT, os.path.getsize(OUT) >> 10, "KB")