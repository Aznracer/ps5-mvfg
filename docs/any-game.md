# Frame generation in any game (experimental)

ps5-mvfg was built for GTA VI. The **any-game loader** (`native/any`) brings its LSFG frame generation to other PS5
games: it learns where a game keeps its display and memory calls, hooks them at launch, and loads the same
in-game module into it. It is a work in progress: tested on a PS5 Pro, firmware 13.60, HDR, 120 Hz TV.

| Game | Title ID | State |
|---|---|---|
| Tokyo Xtreme Racer | PPSA32236 | Works: 40 → 120 and 60 → 120, HDR, 120 Hz, the stats overlay |
| Hogwarts Legacy | PPSA01603 | Works with **anti-lag off** for it; **30 → 60** by default (the game swings between 30 and 60). Frame generation loads 60 s after its display starts (earlier, it closed now and then), without the 1.25 GiB pool (its own menu closed the game). Ghosting in fast camera turns: at 30 real fps LSFG cannot follow the motion and blends the frames - the ghost fix, `flow100` and LSFG's quality shaders did not change that |
| Ghost of Yōtei | PPSA26344 | Refused: it plans all of its memory (13792 of 13794 MiB), so frame generation cannot fit |
| Marvel's Wolverine | PPSA03671 | Refused: it closes within seconds when 128 MiB is taken at its display setup (tested: in its own set, at the top of memory, even unregistered; with nothing of ours it runs) |
| Crimson Desert | PPSA25286 | Refused for now: frame generation loads (with `agcok`), but the game's flip command buffer has room for ~4000 words and LSFG's block is ~6800, so nothing is generated. Needs a way to run the block outside the game's command buffer |

Only **LSFG** works outside GTA VI. MOTION and FSR3 need the game's motion vectors and depth, which are only read
from GTA VI. In other games the menu shows only the rows that work there.

## What you need

- A jailbroken PS5 or PS5 Pro with an ELF loader on port **9021** and the **Web File Manager** on port **8888**.
- Your own `Lossless.dll` (Lossless Scaling 3.x) in `/data/ps5-lsfg/`, as for GTA VI's LSFG. It is never shipped.
- From the release next to this branch:
  - `ps5-fg-anyauto.elf` - **the easy way**: the auto-launcher, sent once
  - `ps5-fg-any.elf` and `ps5-fg-anylearn.elf` - the loader and the learner, sent by hand (steps 1 and 2)
  - `fg_switch.py`, `fg_logs5.py` - set a switch, read the logs (also in `native/any/tools`)

The examples set `ps5ip` to the console's address first:

```
ps5ip=192.168.1.18
```

## The easy way: the auto-launcher

Send it once, with no game running (or add it to your payload manager's autoload):

```
nc $ps5ip 9021 < ps5-fg-anyauto.elf
```

It stays running and arms every game launch (GTA VI has its own auto-launcher and is left to it):

- **A new game**: the first time you play it, it is learned while you play (read-only; a notification says when).
  Close it and start it again: frame generation comes on from then on.
- **A learned game**: hooked at launch, frame generation about 25 s after the game sets up its display.
- **A game known not to work** (Ghost of Yōtei): a notification says why, the game runs as normal.
- **Crash recovery**: a start that never got frame generation running counts as failed. The next start is a *safe*
  one (anti-lag, sharpening and the ghost fix off, frame generation loaded later). After 3 failed starts in a row the game is skipped
  until you delete `/data/ps5-fg/games/<title ID>.state`.
- **Game profiles**: known games get their best Mode the first time (Hogwarts Legacy: 30 → 60). Your menu choice wins
  from then on. Other games start in **AUTO** mode (below).

Its log is `/data/ps5-fg/logs/ps5-fg-anyauto.txt`. Sending it again replaces the running one.

Steps 1 and 2 do the same by hand.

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

**L1 + R1 + click the touchpad.** In other games the menu is one page, every row but Overlay per game:

| Row | Values | Notes |
|---|---|---|
| Mode | AUTO, 40→120, 60→120, 30→60, OFF | AUTO measures the game's own frame rate a few seconds in and picks: 55+ fps 60→120, 36+ 40→120, below 30→60 (it only steps down after that; the row's help says what it picked). 30→60 holds the game at 30 for a steady 60 (the TV goes to 60 Hz from the next launch of that game) |
| Ghost fix | OFF, ON, DEBUG | Puts the real frame back where LSFG smears a subject the camera keeps still, or blends two frames at an edge. DEBUG tints what it replaces (magenta, cyan). Experimental: it does not fix the ghosting of fast camera turns at 30 real fps. From DEBUG, left is ON (right wraps to OFF) |
| Sharpness | OFF ... HIGH | Costs GPU time: off for a heavy game |
| Color & contrast | OFF ... CINEMA | |
| Anti-Lag | OFF, ON | Off by default. Hogwarts Legacy closes with it on |
| Overlay | OFF, STATS | Real / total fps, temperatures, clock, fan, power (shared with GTA VI) |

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
| `ghostfix-debug-<title ID>` | Tints what the ghost fix replaces (live): magenta where the real frames agree, cyan a blend at a moving edge |
| `ghostfix-view-<title ID>` | Shows the ghost fix's test in the generated frames instead of the game (diagnostic) |
| `nopool-<title ID>` | No 1.25 GiB pool for frame generation: LSFG's memory mapped as it is needed. For a game that runs short of memory (on for Hogwarts Legacy by its profile) |
| `ownset-<title ID>` | Our display buffers in a display set of their own (for a game that registers more sets later) |
| `top-<title ID>` | Our display buffers at the top of memory |
| `noreg-<title ID>`, `alloconly-<title ID>` | Diagnostics, no frame generation: the hooks in but nothing of ours / our buffers taken but not registered - tells a memory problem from a display one |
| `reset-<title ID>` | Sets the failed-start count back to 0 at the next launch (the switch removes itself) |
| `agcok-<title ID>` | Test: the frame generation driver goes on when the graphics library's set-up (`sceAgcInit`) returns an error. `0x8a6c0004` (the game set it up its own way, as Crimson Desert does) is carried on past without it; the code is in `ps5-lsfg-err.txt` |
| `antilag-<title ID>` | Anti-lag for that game (the menu's row) |
| `any-off-<title ID>`, `any-40-<title ID>`, `any-gens1-<title ID>`, `any-60hz-<title ID>` | The Mode row: off, 40-120, 60-120, 30-60; none of them: AUTO |
| `rcas-low/-med/-high-<title ID>`, `color-subtle/-vivid/-cinema-<title ID>` | Sharpness and Color & contrast for that game |
| `flow75`, `flow100` | LSFG's motion detection at 75 % / full resolution (read at start, shared). Needs more memory and GPU time |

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
| `game gone`, `last step marker: '7'` | The game closed while frame generation started: try again (the next start is a safe one); if it repeats, turn its anti-lag off |
| `skipped. It did not start 3 times in a row` | Crash recovery gave up on the game: delete `/data/ps5-fg/games/<title ID>.state` to try again |
| `not enough free code space` | The hooks go into the zero padding after the game's code (the learner prints `code space: N zero bytes`). 8 KiB is the roomy layout; from v2 a packed one needs about 6.3 KiB. Less than that: the game cannot be hooked this way. No setting changes it, and do not raise `cave_zeros` in the learned file: the hooks would overwrite the game's code |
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

## Adding what you learn about a game

Known games are the `PROFILES` table in `native/any/anyfg.c`: a name, a reason to refuse it, a default Mode switch, a
longer wait before loading. Add a line for a game you have tested and send a pull request.

## Building

The module (`toolchain/b_any.sh`), the registration hook, then the loaders and the auto-launcher:

```
PS5SX2=<PS5SX2 checkout> bash toolchain/b_any.sh
cd native/any
LLVM_BIN=<llvm bin> bash build_reghook_any.sh
PS5_PAYLOAD_SDK=<payload sdk> bash build_anyauto.sh
<payload sdk>/bin/prospero-clang -Wall -Wextra -Werror -O2 -o ps5-fg-anylearn.elf anyprobe.c
```

`build_anyauto.sh` makes `anyfg.elf` (the loader, = `ps5-fg-any.elf`), `anyfg-auto.elf` (the same with `ANY_AUTO`:
it learns new games itself) and `anyauto.elf` (= `ps5-fg-anyauto.elf`, with `anyfg-auto.elf` embedded).
