# 2nd Super Robot Wars OG - PC port

A native Windows version of 2nd Super Robot Wars Original Generation (PS3, 2012, BLJS10133), playable in English. The PS3 program is recompiled to PC code with [ps3recomp](https://github.com/sp00nznet/ps3recomp) and drawn with Direct3D 12. It does not run in an emulator.

**This repository holds source code only.** No game files, game code, firmware, keys or ready-made .exe. You need your own legally dumped copy of the game and have to build the port yourself.

This is an unofficial fan project, not connected to Bandai Namco, Banpresto, B.B. Studio or Sony.

## Upgrades

- **About 60 fps.** 58.8 fps on average in a 70-second battle recording and 59.8 fps on the map. In the battle, 5 of 69 seconds fell below 59 fps, and the longest single hitch was 0.3 s. Measured on a Ryzen 7 5700X with an RTX 3070. This is the game's own pace, not an unlocked frame rate, and the movies stay at their original 30 fps.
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

- 64-bit Windows, a Direct3D 12 graphics card and a processor with AVX2
- Your own copy of BLJS10133, dumped and decrypted by you
- About 7.4 GB for the installed data and cache, on top of the game files
- To build: Visual Studio 2022 Build Tools, LLVM (clang-cl), CMake, Ninja, Python 3 and the FFmpeg 9.0 headers

## Building

This is a developer build, not a one-click installer.

1. Lay out your files next to `port`. Git ignores all of these folders.

   ```
   disc\                           your decrypted game disc (disc\PS3_GAME\...)
   disc_en\                        the same with the translated files
   work\EBOOT.elf                  the decrypted game program
   work\en\EBOOT_en.elf            the translated program
   ext\rpcs3\                      avcodec-63.dll and avutil-61.dll from RPCS3
   ext\rpcs3\portable\dev_flash\   PS3 firmware files, installed by RPCS3
   ```

2. Make the English files with [og2-translation](https://github.com/srwogs2ndeng/og2-translation). Its `apply.py --eboot-elf` patches the program.
3. Generate the C++ code from your files. This writes only to folders that Git ignores.

   ```
   python port\game\prepare.py
   ```

4. Build. This makes `srwog2.exe` and `Play.exe` in `port\game\build`. `FFMPEG_INCLUDE_DIR` is the folder with the FFmpeg headers.

   ```
   set FFMPEG_INCLUDE_DIR=C:\path\to\ffmpeg-headers
   port\game\build.cmd
   ```

5. Put both programs in a folder called `play`, copy `game.ini.example` there as `game.ini`, set `root=` and start `Play.exe`. Saves go to `play\data`.

Checked on 31 December 2026: in a fresh clone, `prepare.py` generated exactly the code the tested game was built from (337 files). A full build of this source compiled, and the game started, began its first-time install and ran for a minute without errors. That was one Windows PC with the tools already installed.

## What is in here

- `port/game`: this game's own code, launcher and build files
- `port/ps3recomp`: the toolkit with this port's fixes, based on upstream commit `e85647a`
- `port/*.py`: scripts for hidden test runs, frame times and sound checks
- `port/NOTES.md`: technical notes, settings and open points

## Credits

- [ps3recomp](https://github.com/sp00nznet/ps3recomp) by Ned Heller / sp00nznet (MIT)
- [og2-translation](https://github.com/srwogs2ndeng/og2-translation) for the English translation
- SPU queue code adapted from Yakuza-Kenzan-Recomp (MIT, Ned Heller / sp00nznet) and dod3-recomp (MIT, soyjxck and contributors)
- [RPCS3](https://rpcs3.net), used as the reference for correct behaviour

The code is under the [MIT licence](LICENSE). Libraries in `port/ps3recomp/third_party` keep their own licences. The game and its characters belong to their owners.
