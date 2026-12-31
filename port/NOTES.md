# Port notes: Dai-2-Ji Super Robot Taisen OG (BLJS10133)

What was changed, switched on or worked around, and why. All generated code and
game or firmware bytes stay out of git. Paths such as `..\work` and `logs\` are local folders that are not in this repository.

## Layout

- `ps3recomp\`: the toolkit, branch `srwog2`; every change is a commit on it.
- `game\`: the project (CMake, `build.cmd`, `lift_jobs.py`). `game\recompiled`,
  `game\spu`, `game\spu_jobs`, `game\spu_ext` are generated.
- `run\`: saves and install (`ja` or `en`). `logs\`: test runs.
- `run.py` (hidden desktop runner), `ctl.py` (buttons for a running game),
  `par.py` (several runs), `sheet.py` (picture sheet), `perf.py` (flips/s, CPU
  per thread), `prof.py` (outside sampling profiler, names from the linker map).

## Rebuild

`setup\setup.py` does everything from the game copy on, see the main README; `--until <step>` stops early, `--keep` leaves the build files.
By hand, with Visual Studio 2022 Build Tools, LLVM, CMake, Ninja and Python 3, the files go next to `port`:

    disc\ disc_en\                  the game copy, and the same with the translated files
    work\EBOOT.elf                  the decrypted program (RPCS3: Utilities, Decrypt PS3 Binaries)
    work\en\EBOOT_en.elf            the translated program (og2-translation, build_eboot.py)
    ext\rpcs3\                      RPCS3 with its FFmpeg DLLs and the installed firmware (portable\dev_flash)

`game\build.cmd` then builds srwog2.exe and Play.exe. They run from any folder with a `game.ini` (see game.ini.example).

`python game\prepare.py` runs steps 1 to 4 for the English program. The steps by hand (Japanese program):

1. PPU: `python ps3recomp\tools\ppu_lifter.py ..\work\EBOOT.elf --functions game\out\functions_all.json --hle-stubs game\out\EBOOT.imports.json --code-end 0xC3DF64 --chunks 96 -j 10 -o game\recompiled`
2. SPU images: `python ps3recomp\tools\build_spu_workloads.py --images game\spu\images --lifted game\spu --out game\spu\spu_workloads.c --constructor --merge-chunks --title srwog2`
   The sixth image is the PSSG job policy module, raw code wrapped as an ELF.
3. Job modules: `python game\lift_jobs.py` (72 modules in .rodata from 0xCCB700).
4. ATRAC3 decoder: `python ps3recomp\tools\spu_lifter.py --auto-functions flashATRAC.pic --reloc --merge-chunks --code-end 0x54D0 --symbol-prefix atrac_ --output game\spu_ext\atrac`
   plus `python game\make_atrac_reg.py flashATRAC.pic`. The firmware file is on the disc.
5. `game\build.cmd` (clang-cl, ninja, 12 jobs).

## Game-specific settings and overrides

- `GCM_FIFO_SEGMENT` (set by `run.py`): size of the command ring segments.
  Without 0x8000 the graphics queue stalls at the start of the story.
- `SPU_INTERP_UNLIFTED=1`: SPU code without a lift runs in the interpreter.
- `PS3_DEV_FLASH`: the firmware folder, installed by RPCS3 from the disc's own update (`ext\rpcs3\portable\dev_flash`).
- `PS3_EDAT_CACHE`: decrypted copies are named by content.
- `PS3_PRIO_START`: on by default. The movie stays silent without it.
- `PS3_ENTER_BUTTON=circle`: the Japanese console setting.
- `PORT_HARNESS`: the project's own entry point.
- MultiStream and the ATRAC3 decoder are compiled with AVX2 (not FMA), so the
  program needs a CPU with AVX2.

- `cpu_check.c`: stops with a message on a CPU without AVX2 and FMA (`CPU_CHECK_FAIL=1` tests it).
- `fma.c`: `fma` and `fmaf` as the processor's own instruction. The static C library that setup downloads (SDK 10.0.26100) has a
  software `fma`, 10 ns instead of 3, and the lifted code calls it for every fmadd: the map ran at 44 fps instead of 60.
- Display clock: 59.94 Hz (was 62.5 Hz in the toolkit, 4% too fast).
- `ppu_poll_wait`: the lifter marks loops that only reread one word (one in this
  game, 0xB5C1B8); the thread sleeps until the next graphics report or 1 ms.

## Behaviour that differs from a console

- `chmod` is accepted and ignored.
- A sdata file that is already plain is opened as it is.
- `cellMsgDialogClose`: the delay argument is not passed on.
- Line strips and loops split over two batches lose the joining segment.
- Shader window origin (WPOS), shadow-compare and gamma texture modes, and
  reads of DEPTH24 (0x90) surfaces are not handled specially.
- With movies switched off (`PS3_NO_SAIL=1`, tests only) movies end at once.

## Renderer changes made for this game

Multi-size render targets, display buffer used as a scratch surface, back buffer
snapshot on demand, kept display buffers, deferred resource release, guest
scissor, line primitives, per-draw shader constants, alpha test (at 8 bits on
8-bit targets), depth copy channel order, depth clip/clamp from
ZMIN_MAX_CONTROL, full mip chains. Switches for comparison: `RSX_NOSCISSOR`,
`NO_ALPHATEST`, `RSX_DEPTHCLAMP`, `RSX_NOMIPS`, `DEPTH_OFF`.
Diagnostics: `RSX_CAP*`, `RSX_FRAMELOG`, `RSX_SKIPCYCLE`, `CELLMARK_DUMP_DENSE`,
`SPU_GETLOG`; the rest is in `ps3recomp\docs\DIAGNOSTICS.md`.

## Code taken from other ports

- LFQueue: adapted from Yakuza-Kenzan-Recomp (MIT, (c) 2026 Ned Heller /
  sp00nznet) and dod3-recomp (MIT, (c) 2026 soyjxck and contributors).
- SPU `bind_queue` / `receive_event`: adapted from Yakuza-Kenzan-Recomp.
- runtime_analyst's patches 0001-0019 are separate commits.
- FFmpeg runtime libraries come from `ext\rpcs3`.

## State on 2026-12-31

Builds are numbered; b64 (English) is the state of this repository, apart from `fma.c`.
Players start `Play.exe` (game\launcher.c) next to srwog2.exe. It reads the game files from the folder in game.ini, root=.
b49 is the Japanese program (default --elf/--disc); b56 and b58 are older English builds.
English lift: as for Japanese with ..\work\en\EBOOT_en.elf, game\out\functions_en.json, `--code-end 0xC45D18`
(24 extra code pieces at 0xC45930-0xC45D18). The SPU images are byte-identical.

Seen working in English: boot, movies, title, story, story choice, maps 1 to 3, attack, battle, result, intermission, save, load,
overwrite, mid-map save and CONTINUE. Farthest point: map 3, enemy phase of turn 2.

Sound (b59 to b64), measured from recordings, not by ear:
- Effects and voices (port 0) ran at double speed: cellAudioCreateNotifyEventQueue also subscribed the queue, so the mixer got every
  period's event twice. Now only cellAudioSetNotifyEventQueue subscribes. SurMixer's key 0 means its own queue.
- A late mixer no longer gets a backlog of events; its thread runs at a higher host priority, the synthesizer's SPU thread too.
- The menu sound equals the one from the pure SPU interpreter block by block for its first blocks and repeats bit for bit.
- Block-edge jumps in a battle recording: 1064 (b58) to 124, the level of the mid-block control (135).
- 146 samples of 57 s of battle reach full scale and are clipped, in runs of up to 6 samples. Left as it is.
- Rear channels are mixed at 0.5 (RPCS3: 0.707); not compared with a console.
Speed in battle, normal priority, built by setup.py: 59.37 fps over 75 s, 5 of 74 seconds below 59, longest frame 270 ms; map 59.93 fps.

Tools: `run.py --normal` (normal priority); `--set AUDIO_RATE=1` (rate, late blocks, longest step of the sound thread),
`--set AUDIO_WAV=<file>` (mix), `--set AUDIO_WAV_PORTS=<prefix>` (each port), `--set SPU_INTERP_IMG=<id>` (one SPU image interpreted);
paths must be absolute. sound_check.py, ports_check.py, edges.py read the recordings; frames.py and fps5.py read FRAME_TIMES files;
cpu.py lists what loads the PC; play_test.py runs Play.exe hidden and muted. Recordings and frequent pictures cost frames on a busy disk.
Saves for tests: logs\home_battle (map 3, end turn 2 to get attacked), logs\home_map3.

Open:
- Nothing after map 3 turn 2 was played. A real controller was never tried. Sound was never judged by ear.
- Shader window position, fp_alpha.y/z, shadow-compare and gamma textures, DEPTH24 reads; cellMsgDialogClose delay.
- Translation leftovers: some kanji labels, text wider than its box; chapter 2 narration cut at the left edge (not compared with RPCS3).
