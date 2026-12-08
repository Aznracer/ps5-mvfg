# Frame generation in any game (experimental)

ps5-mvfg was built for GTA VI. The **any-game loader** (`native/any`) brings its LSFG frame generation to other PS5
games: it learns where a game keeps its display and memory calls, hooks them at launch, and loads the same
in-game module into it. It is a work in progress: tested on a PS5 Pro, firmware 13.60, HDR, 120 Hz TV.

| Game | Title ID | State |
|---|---|---|
| Tokyo Xtreme Racer | PPSA32236 | Works: 40 → 120 and 60 → 120, HDR, 120 Hz, the stats overlay |
| Hogwarts Legacy | PPSA01603 | Works with **anti-lag off** for it; best as **30 → 60** (the game swings between 30 and 60). Now and then it closes while frame generation starts: launch again. Ghost fix experimental |
| Ghost of Yōtei | PPSA26344 | Refused: it plans all of its memory (13792 of 13794 MiB), so frame generation cannot fit |

Only **LSFG** works outside GTA VI. MOTION and FSR3 need the game's motion vectors and depth, which are only read
from GTA VI. Leave the menu's Generator row alone in other games: it is shared with GTA VI's setting.

## What you need

- A jailbroken PS5 or PS5 Pro with an ELF loader on port **9021** and the **Web File Manager** on port **8888**.
- Your own `Lossless.dll` (Lossless Scaling 3.x) in `/data/ps5-lsfg/`, as for GTA VI's LSFG. It is never shipped.
- From the release next to this branch:
  - `ps5-fg-anylearn.elf` - learns a game (read-only)
  - `ps5-fg-any.elf` - the loader
  - `fg_switch.py`, `fg_logs5.py` - set a switch, read the logs (also in `native/any/tools`)

The examples set `ps5ip` to the console's address first:

```
ps5ip=192.168.1.18
```

## 1. Learn the game (once per game, and after a game update)

Launch the game and get into gameplay, then send the learner. It only reads the game:

```
nc $ps5ip 9021 < ps5-fg-anylearn.elf | tee learn.txt
```

It waits 20 s, then writes `/data/ps5-fg/games/<title ID>.txt`: the display registration's and the flip's import
slots, the memory allocator's, the pad's, and the free space at the end of the game's code and data where the hooks
go. The report ends with `learned: /data/ps5-fg/games/<title ID>.txt`.

## 2. Run frame generation

Close the game, send the loader, then launch the game within 2 minutes:

```
nc $ps5ip 9021 < ps5-fg-any.elf | tee run.txt
```

The loader lists the learned games (and says why one cannot be used), waits for the launch, hooks the game, and about
25 s after the game sets up its display it loads frame generation. "FRAME GEN ON" appears on screen. The loader then
stays in the background and reads the sensors for the stats overlay until the game closes.

On macOS use `/usr/bin/nc` (a Homebrew `nc` can fail with "No route to host").

## 3. The menu

**L1 + R1 + click the touchpad.** In other games these rows matter:

| Row | Values | Notes |
|---|---|---|
| Mode | 40-120, 60-120, 30-60, off | Per game. 40-120 needs the game at 40 or above, 60-120 at 60 or above; 30-60 holds the game at 30 for a steady 60 (the TV goes to 60 Hz from the next launch of that game) |
| Anti-lag | off, on | Per game, off by default. Hogwarts Legacy closes with it on |
| Sharpening | off ... high | Shared with GTA VI. Costs GPU time: off for a heavy game |
| Stats overlay | on / off | Real / total fps, temperatures, clock, fan, power |

## 4. Switches (no menu needed)

A switch is a file or folder in `/data/ps5-fg/switches`. `fg_switch.py` sets one through the Web File Manager:

```
python3 fg_switch.py $ps5ip on  <name>
python3 fg_switch.py $ps5ip off <name>
python3 fg_switch.py $ps5ip show <name>
```

| Switch | What it does |
|---|---|
| `ghostfix-<title ID>` | The ghost fix (live): where the two real frames agree and LSFG's frame does not - a third-person character the camera keeps in place - the real pixel is put back |
| `ghostfix-debug-<title ID>` | Tints in magenta what the ghost fix replaces (live) |
| `antilag-<title ID>` | Anti-lag for that game (the menu's row) |
| `any-off-<title ID>`, `any-gens1-<title ID>`, `any-60hz-<title ID>` | The Mode row: off, 60-120, 30-60 |
| `flow75`, `flow100` | LSFG's motion detection at 75 % / full resolution (read at start, shared). Needs more memory: Hogwarts Legacy closes with `flow100` |

The Web File Manager deletes in the background: give it a second before checking.

## 5. When something goes wrong

Right after a run, with or without the game:

```
python3 fg_logs5.py $ps5ip
```

| You see | Meaning |
|---|---|
| `cannot be used: not enough free ... space` | The game leaves too little room at the end of its code or data for the hooks |
| `seen_calls 0` | The display registration was never seen (learn the game again after an update) |
| `120 Hz: ... ConfigureOutput 0x80290016` | The game does not declare 120 Hz; the loader declares it for the run (it should not show any more) |
| `module_start returned 10` and `OUT_OF_DEVICE_MEMORY` | Not enough memory for LSFG |
| `game gone`, `last step marker: '7'` | The game closed while frame generation started: try again; if it repeats, turn its anti-lag off |
| `compressed display buffers (DCC)` | Handled: our buffers mirror the game's metadata, the copy-in decompresses |

## How it works

1. **Learn** (`anyprobe.c`): read-only. Finds the game's GOT slots by the libraries' resolved addresses, the PLT stubs
   that use them, and the zero tails of the text and the last writable segment.
2. **At launch** (`anyfg.c`):
   - declares high frame rate for the run (`attribute3 |= 0x80040` in the process's app info: without it
     `sceVideoOutConfigureOutput(15)` answers `0x80290016`);
   - a reservation hook on `sceKernelAllocateMainDirectMemory` (`resvhook.c`) takes 1280 MiB before a greedy game takes
     everything, given back at the display registration;
   - the registration hook (`m2r/reghook.c`, built with `REG_ANY`) asks for 120 Hz, allocates our 4 display buffers and
     registers them with the game's (in a set of their own when the game's buffers carry DCC metadata);
   - 25 s later the module is loaded through the game's flip (`m3b3/m3b3c.c`, as for GTA VI).
3. **The module** runs with `any_mode` set: GTA VI's fixed addresses and its GTA-only parts (motion-vector view,
   UI masks, upscaler, FM radio, dcbprobe) are off; LSFG is the generator; HDR follows the registered format.
   Per-game switches are named `<switch>-<title ID>`.
4. **Data space**: the hooks' records live in the game's own zero tail - 3 pages when there is room, packed (9 KiB),
   or small (2.8 KiB, without the GTA-only allocator log) for games like Hogwarts Legacy.

Diagnostics in `native/any`: `anymem.c` (the game's direct-memory calls), `anyattr.c` (its app-info attributes),
`anyscan.c` (memory block sizes in its code), `anygot.c` (where its display registration goes).

## Building

As the module (`toolchain/b_any.sh`), then the loader:

```
PS5SX2=<PS5SX2 checkout> bash toolchain/b_any.sh
cd native/any
LLVM_BIN=<llvm bin> bash build_reghook_any.sh
<payload sdk>/bin/prospero-clang -Wall -Wextra -Werror -O2 -DM3B3C_EMBED_DLL=0 -I. -I../m2r -I../m3b3 -I../m3b2 \
  -o ps5-fg-any.elf anyfg.c part_m2inj.c part_m3b3c.c ../m3b3/vk_blob.o
<payload sdk>/bin/prospero-clang -Wall -Wextra -Werror -O2 -o ps5-fg-anylearn.elf anyprobe.c
```
