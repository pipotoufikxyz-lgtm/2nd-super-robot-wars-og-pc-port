# 2nd Super Robot Wars OG - PC port

A native Windows version of 2nd Super Robot Wars Original Generation (PS3, 2012, BLJS10133), playable in English. The PS3 program is recompiled to PC code with [ps3recomp](https://github.com/sp00nznet/ps3recomp) and drawn with Direct3D 12. It does not run in an emulator.

**You need your own copy of the game.** The launcher builds the PC version from it, on your PC. No game files, game code, firmware or keys are in this repository or in the download.

This is an unofficial fan project, not connected to Bandai Namco, Banpresto, B.B. Studio or Sony.

![Battle in the PC version](docs/battle-1.jpg)

| | |
|---|---|
| ![Title screen](docs/title.jpg) | ![Story scene in English](docs/story.jpg) |
| ![Map](docs/map.jpg) | ![Unit page](docs/unit.jpg) |

## Play

1. Download **OG2 Launcher.exe** from the [latest release](https://github.com/pipotoufikxyz-lgtm/2nd-super-robot-wars-og-pc-port/releases/latest).
2. Choose your game copy: the folder that contains `PS3_GAME`, or the disc as an `.iso` or `.zip`.
3. Wait for setup to finish, then press Play.

![The launcher during setup](docs/launcher-setup.png)

The launcher gets its tools, puts in the English text, builds the PC program and removes the tools again. Setup took 20 minutes on a Ryzen 7 5700X (8 cores) with a fast connection. Fewer cores or a slower connection take longer. You can pause it or close it at any time, and it continues where it stopped.

Good to know:

- Your game copy is only read, never changed. It must be a decrypted, unmodified dump of disc BLJS10133, like the ones RPCS3 plays.
- Everything goes into one folder, `Games\OG2-PC` unless you choose another. To uninstall, delete it.
- Keep 20 GB free. The finished game takes about 16 GB, including the game data that the first start installs.
- No administrator rights are needed. The tools come from their official sources and are checked before use: a C++ compiler, Microsoft's C++ and Windows build files, CMake, Ninja, Python, RPCS3 and the translation.
- RPCS3 is used only to open the game program and the PS3 system software on your disc. The game itself runs without it.
- The launcher is not signed, so Windows may show a warning the first time.

## Upgrades

- **About 60 fps.** 59.4 fps on average in a 75-second battle and 59.9 fps on the map. In the battle, 5 of 74 seconds fell below 59 fps, and the longest single hitch was 0.3 s. Measured on a Ryzen 7 5700X with an RTX 3070. This is the game's own pace, not an unlocked frame rate, and the movies stay at their original 30 fps.
- **Correct speed.** The display clock runs at 59.94 Hz. The toolkit's 62.5 Hz made the game 4% too fast.
- **English** through the fan translation [og2-translation](https://github.com/srwogs2ndeng/og2-translation).
- **Window or fullscreen**, switched with F11 or Alt+Enter. The window can be resized and keeps the picture's shape. It opens at 1280x720.
- **Keyboard controls**, plus support for XInput (Xbox-style) controllers.
- **Save list** with chapter, funds, turns and date, and a question before a save is overwritten.
- **Sound fixes.** Effects and voices ran at double speed and battle sound was garbled; both are fixed.
- **Picture fixes** for story backgrounds, colours, transparency, distant textures and long shaders.

There is no higher internal resolution, widescreen change or unlocked frame rate.

## What has been tested

Working in English: start, movies, title, story, story choice, maps 1 to 3, battles, results, intermission, saving, loading, saving during a map, and CONTINUE.

Not tested or still open:

- Nothing after turn 2 of map 3 has been played.
- XInput support has not been tried with a real controller.
- Sound was checked by measuring recordings, not by ear. Very loud battle moments clip slightly.
- Some Japanese labels remain, and some English text is wider than its box.
- A few rare shader and depth-texture modes are not handled. See [port/NOTES.md](port/NOTES.md).

## Controls

| PS3 | Keyboard |
|---|---|
| D-pad | Arrow keys |
| Circle / Cross | X / Z |
| Square / Triangle | A / S |
| L1 / R1 | Q / W |
| L2 / R2 | 1 / 2 |
| Start / Select | Enter / Tab |
| Fullscreen | F11 or Alt+Enter |

X confirms and Z goes back, because the game uses the Japanese button layout. On an Xbox-style controller that is B and A.

## Requirements

- 64-bit Windows 10 or 11, a Direct3D 12 graphics card and a processor with AVX2 and FMA (Intel from 2013, AMD from 2015)
- Your own copy of BLJS10133
- An internet connection for setup

## Building by hand

The launcher runs [port/setup/setup.py](port/setup/setup.py), which also works without it:

```
python port\setup\setup.py --game D:\Dumps\BLJS10133 --base D:\Games\OG2-PC --keep
```

`--keep` leaves the tools and build files in place, for working on the port. The steps one by one, for a PC with Visual Studio 2022 Build Tools and LLVM, are in [port/NOTES.md](port/NOTES.md). `python launcher\build.py` builds the launcher itself with the C# compiler that is part of Windows.

## What is in here

- `launcher`: the launcher
- `port/setup`: the setup steps the launcher runs
- `port/game`: this game's own code, launcher and build files
- `port/ps3recomp`: the toolkit with this port's fixes, based on upstream commit `e85647a`
- `port/*.py`: scripts for hidden test runs, frame times and sound checks
- `port/NOTES.md`: technical notes, settings and open points

## Credits

- [ps3recomp](https://github.com/sp00nznet/ps3recomp) by Ned Heller / sp00nznet (MIT)
- [og2-translation](https://github.com/srwogs2ndeng/og2-translation) for the English translation
- SPU queue code adapted from Yakuza-Kenzan-Recomp (MIT, Ned Heller / sp00nznet) and dod3-recomp (MIT, soyjxck and contributors)
- [RPCS3](https://rpcs3.net), used as the reference for correct behaviour

The code is under the [MIT licence](LICENSE). Libraries in `port/ps3recomp/third_party` and the FFmpeg headers in `port/ffmpeg-headers` (LGPL 2.1) keep their own licences. The game and its characters belong to their owners.
