# STAR technical notes

For anyone who wants to change or fork STAR (Shadow Tower Abyss Recomp), with or without an AI assistant. This is
what was learned about the game and the port while building it: how the pieces fit, where things live in the game's
memory, what is known to be wrong, and what cannot be had from this design. It is a map, not a tutorial; the code
comments carry the details and name the functions mentioned here.

Everything below was found by reading the game's compiled code (Ghidra) and by measuring runs. There is no source
code of the game. Function names like `FUN_001c4760` are Ghidra's: the number is the address.

**Every address in this file is for one program only:** `SLPS_252.17` from the Japanese disc (SLPS-25217) with the
2011 English fan patch, 1,056,944 bytes, SHA-256
`3c2097cd15ae6957ce7dfd5c424a073156ac22eb9ef21a744dc2f34ded12c6d8`. STAR refuses any other program at start-up
(`checkDisc` in `src/main.cpp`). The unpatched Japanese program was never tried. Only the program is checked: the
game's text is in `TARGET/STAZ.STZ`, which STAR does not look at.

**Another version of the program** (another revision of the English patch, a translation made on top of it, the
unpatched Japanese disc): when STAR refuses one, the log (`logs/play_last.log`) says which 4 KB pieces of it differ
from the supported program, by address, and whether they lie in the code (up to `0x1ef700`) or in the data after it
(`[disc]` lines; `src/star/disc_pieces.h` holds the supported program's fingerprints, made by
`tools/disc_pieces.py`; no game data). Data only: such a version could run on the same translated code, with the
English-only text fixes switched off for it. Code: it needs a translation of its own, and every fix checked
against it. `STAR_TEST_ELF_POKE=<hex address>:<hex byte>,...` changes bytes of the program as it is read, to test
this.

## Contents

1. What STAR is made of
2. Building, and the rules that save hours
3. Fixes made to the runtime for this game
4. How the game works (frame, display, input, player, items, maps, creatures, sound, effects, text, shadows)
5. STAR's features and how each is done
6. Known issues
7. Hard limits
8. Testing without a screen: switches, tools, method
9. Settings and defaults

---

## 1. What STAR is made of

STAR is a static recompilation: the PS2 program's MIPS code is turned into C++ once, compiled, and run on a runtime
that stands in for the PS2 (memory, kernel calls, the IOP sound processor, the GS graphics chip). No game data is in
the repository; everything is read from the player's own disc image.

| Folder | What it is |
|---|---|
| `src/` | STAR's own layer: start-up and disc check (`main.cpp`), the launcher, every game-specific fix and feature (`src/star/`) |
| `runtime/` | The PS2 runtime and recompiler, from God Hand: Rearmed's improved copy of PS2Recomp, with fixes marked `STAR` |
| `thirdparty/pcsx2`, `thirdparty/pcsx2-gs` | PCSX2's GS renderer built as `pcsx2gs.dll` (Vulkan), with STAR's additions |
| `recomp/` | Recompiler inputs: the function list, entry points, library names and bindings |
| `tools/` | Build script, analysis scripts, Ghidra scripts |
| `generated/` (not in git) | The recompiled game, about 19,500 functions; rebuilt from the disc |
| `game/` (not in git) | Files copied off the player's disc for the build |

The main files of `src/star/`:

| File | Job |
|---|---|
| `game_fixes.cpp` | Hooks on game functions: sound start-up, scanmask, analog aiming, mouse and keyboard play, late input, the "in view" test, text fixes |
| `frame_double.cpp` | Smooth motion: in-between pictures made from the game's own drawing stream |
| `live_look.h` | What the game thread tells the picture worker about the mouse's turn each frame |
| `shadow_volumes.cpp` | Creature shadows up close, and the data for "shadows stop at walls" |
| `bindings.cpp` | Rebindable mouse and keyboard controls |
| `options.cpp` | One table of every setting: label, note, choices, default, presets. The launcher and the F2 menu both draw from it |
| `settings_menu.cpp` | The in-game F2 pages (Graphics, Gameplay, Experimental, Debug) |
| `debug_menu.cpp` | The F2 Debug page's tools: items, creatures, jumps between maps |
| `launcher.cpp` | The launcher window (ImGui on the game's own window) |

Disc contents, for orientation: `SLPS_252.17` (program), `IOPRP250.IMG` (IOP update), `TARGET\STAZ.STZ` (all game
data, 253 MB), `OPENING/PROLOGUE/ENDING.PSS` (movies), `STA_SR/STA_TI/STA_GO.ADX` (CRI ADX music). The program is
stripped and uses Sony's SDK 2.5 libraries. It holds no debug menu of its own: only file name formats
(`map/m%4.04dm.stm`, `chr/c%4.04dm.stm`, `item/i%4.04dm.stm`, `scr/chr00NN_.bin`, `se/m%03ds.mse`).

## 2. Building, and the rules that save hours

Windows, Visual Studio 2022 Build Tools (MSVC, CMake, Ninja), Python 3. All steps go through one script:

```
python -I tools/build.py recomp       build the recompiler
python -I tools/build.py generate     recompile game/SLPS_252.17 (recomp/sta.toml) into generated/
python -I tools/build.py vu           compile the game's VU1 microcode ahead of time into generated/vu1
python -I tools/build.py configure    CMake configure into build/
python -I tools/build.py build        compile STAR.exe and pcsx2gs.dll into build/bin
python -I tools/build.py boot         a hidden, time-capped test run
```

How the function list was made (only needed again if the recompile is redone from scratch): Ghidra with the
ghidra-emotionengine-reloaded add-on exports the functions; `tools/make_config.py` merges Ghidra's loose `entry_`
fragments into functions and closes gaps between functions (switch cases Ghidra left out), keeping every old
fragment start as an entry point; `tools/find_code_pointers.py` adds function-pointer targets Ghidra missed;
`tools/sce_scan.py` names Sony library functions by fingerprint so the runtime can bind them.

Rules learned the hard way:

- **Never edit a header that the generated code includes** (`ps2_runtime.h`, `ps2_memory.h`, `ps2_vu1.h`,
  `ps2_vu1_hooks.h`). All ~18,600 generated files rebuild. Even restoring the file with git gives it a new date and
  does the same. Put new runtime entry points in headers the generated code does not include.
- **A compiled program cannot take a PNACH-style code patch.** Every change to the game's behaviour is a hook: a
  replacement for one recompiled function that does something and then (usually) calls the original.
- **A resume address must be a registered entry point.** The recompiled code can only be re-entered at addresses
  the recompiler knows. Two early crashes were resumes inside code Ghidra had not attributed to a function. After
  changing the function list, check that every `jal`/`jalr` return address is a resume point
  (`tools/audit_resume_points.py`).
- **Calling a game function from the host must run it to its end.** Generated code returns early at the scheduler's
  safe points (every call, every backward branch) and expects to be resumed. A host caller that does not allow for
  that gets a half-finished answer. `callGame` in `debug_menu.cpp` wraps the call in
  `eeScheduler().beginHostCall()`; do the same for any new call.
- **VU1 microcode is compiled ahead of time.** The game uploads one program set (one 15,472-byte upload). Only
  about two thirds of it can be found in the program file; the whole image exists only while the game runs. A run
  that meets microcode it has no compiled code for writes the image to `logs/vu1_missing` and says so in its log
  (`[vu1-aot] ... the rest interpreted`); the `vu` step picks that file up. A first build from scratch therefore
  goes build, boot, vu, build (`docs/BUILDING.md`). With nothing compiled the game ran at about a third of full
  speed.
- **Line endings.** Several files are CRLF (`STAR settings.ini`, `pcsx2gs_api.h`, the runtime's input files, some
  shaders). `sed -i` in Git Bash silently turns them into LF and the whole file shows as changed.
- **The shader table.** A new `ShaderConvert` entry in the renderer must also be listed in `HasColorOutput`
  (`GSDevice.h`), or its pass writes no colour.

**Taking a change from God Hand: Rearmed.** `runtime/` and `thirdparty/pcsx2-gs/` began as its copies at its commit
`c329b9c` and have STAR's own changes on top, so its patches do not apply as they are (and `git apply` trips over
the line endings). `tools/merge_upstream.py <base> <theirs> <paths> [--write]` does a three-way merge per file from
a clone in `upstream/God-Hand-Rearmed`, setting CRLF aside and putting it back. Most of its newer commits rewrite
God Hand's own functions and are of no use here; what touches the shared code is worth a look. Taken so far: the
shader warm-up (`94992e1`, `b380c09`) and unmapped SDL joysticks (`1ebd8fd`, `57019bf`, without `touchpad()`, which
belongs to another change of theirs).

## 3. Fixes made to the runtime for this game

These were faults of the runtime that this game exposed. Any other game on the same runtime would meet them too.

| Symptom | Cause | Where |
|---|---|---|
| Stuck in `sceCdInit` at boot | SIF RPC functions of SDK 2.5 had no names to bind | `recomp/sta_hle_bindings.csv` |
| No sound server; weapons dead; music cues missing | The game's sound RPC server thread (priority 0x30) only runs on a PS2 while the main thread blocks in a synchronous RPC; the runtime's RPCs never block | `soundCommandHook` in `game_fixes.cpp` yields before command 0x20000 |
| Menu never appears after Start | Sony's MCMAN paces its memory card probe with `SetAlarm`, which was a stub | IOP alarms in `ps2xIOP/.../iop_emulator.cpp` |
| Movies freeze or break up | The toIPU DMA ignored the tag a chain restart writes into CHCR, and could be re-entered before its registers moved on | `ps2_memory.cpp` (toIPU) |
| Movies split in two halves, flicker | `GsSetCrt` did not set SMODE1 / SYNCV as the BIOS does, so the renderer misread the video mode | `Kernel/Syscalls/System.cpp` |
| A one-shot music cue loops for ever | The IOP stream module follows its voice with the SPU2 interrupt, which the SPU2 lacked | `iop_spu2.cpp` |
| Attacks stop working some time after loading a save state | SPU2 DMA progress was kept outside the saved state; after a load the last transfer read as still running, and the game takes no attack until its weapon sounds are uploaded | `resetSpu2DmaProgress()` in `IopEmulator::loadState` |
| Stutter with sound drop-outs the first time an effect appears | A shader compile stops the GS thread 30-100 ms and its queue of 64 chunks blocked the game | `gs_threaded_backend.cpp`: the queue may grow while its oldest chunk is under 150 ms old |
| Stutters when walking into a new area, disc image on a hard disk | The image was read with plain blocking reads while the game waits | `ps2_cd_image.cpp` reads the whole image through once in the background at start (`PS2X_CD_WARM=0` turns it off) |
| A field (16.7 ms) of delay on every 2D screen | The field was handed to the GS at the vblank, before the game's display swap | `PS2X_GS_VSYNC_AFTER_FLIP=1` (set in `main.cpp`) |
| "(Not Responding)" and a white tint over a running game | Windows flags the window although its loop runs | `window_watch.cpp` turns window ghosting off |

Two renderer options inherited from God Hand: Rearmed are switched off in `main.cpp` because this game uses a
16-bit depth buffer: `PS2X_PCSX2_PRECISE_DEPTH=0` and `PS2X_PCSX2_PERSPECTIVE_SHADING=0`.

## 4. How the game works

### The frame

Game logic runs at **30 frames a second**; the display at 60 fields. The play loop is `FUN_0012b350`, once per
frame:

`FUN_00155370` (wait for the vblank, swap) -> `FUN_0015fc10` (read the pad) -> `FUN_001296c0` -> `FUN_001552a0` (hand
the frame built **last** time to VIF1) -> `FUN_0012a520` (the logic, f12 = 1/30) -> `FUN_0012a070` (build the next
frame's drawing list).

Two consequences that shape everything else:

- A frame's picture is sent for drawing **one frame (33 ms) after** the input that made it was read.
- The game tests what is in view with the camera of the frame **before** the one it then draws with.

1/30 appears as an inline constant 14 times and 30.0 32 times in the code. There is no single frame-time variable,
so the logic cannot simply be run at 60.

The vblank handler `FUN_001e8cb0` shows each logic frame twice, once per field, into alternating buffers (pages 0
and 0x8c; depth at page 0x118, 16 bits, 640x448). In play the video mode is interlaced.

### Full-screen passes after the scene

The driver is `FUN_00159680`; the byte at 0x2f2078 says which passes run.

| Pass | Function | Note |
|---|---|---|
| Scanmask blend (the previous frame on every other line) | `FUN_00158bf0` sets GS SCANMSK through `FUN_001543e0(register, value)` | Blinking edges on a progressive screen. STAR turns SCANMSK 2/3 into 4, as PCSX2's "Remove Scanmask Blur" patch does |
| Turn shift (the picture copied onto itself, shifted, in 32-pixel strips while turning) | `FUN_00158bf0` | Made for interlaced TVs; smears and snaps on a PC. STAR skips it |
| Flicker filter (the picture blended one line down) | `FUN_00158900` | Setting `flicker_filter` |
| Glow (the picture at 256x256 added back four times) | `FUN_001580e0` | Setting `glow` |
| Fades | `FUN_00153b50`, `FUN_00153d80` | |

2D quads go through `FUN_00155bd0` / `FUN_00155ac0` -> `FUN_00155db0` -> VU1 program 0x3c30.

### The drawing stream (what smooth motion reads)

One frame is one VIF1 job of about 1-2.4 MB.

- **Camera:** UNPACK of 16 quad words to VU1 address 0 and of 4 to address 16 (the view matrix), three times a frame
  (main view, the shadow buffer's own projection, main again). The view matrix in game memory is at 0x2f16c0.
- **Objects:** UNPACK of 4 quad words to address 24 (the piece's matrix), more bones at 28 / 32 / 36 (the count is in
  `VU 40.w & 3`), then vertices relative to TOPS; VU1 program 0 sets up, 0x4b0 draws.
- **Sprites (particles):** a 0x30-byte record sent with VIF code `0x6c03c002`, drawn by the program at 0x4ee.
- **Shadow volumes:** program 0x678, see Shadows below.
- The game's packet builder: `FUN_00154a80(n)` gives the next n quad words of the packet being built;
  `FUN_00176ae0` commits it into a layer.
- Every model piece is drawn by `FUN_0016dc70` or `FUN_0016ded0` (a0 = piece, a1 = the model's draw object, a2 =
  its instance).

### What is "in view"

`FUN_00153fa0` (a0 = sphere x y z r in the world) answers: -1 outside (not drawn), 0 inside, 1 across the view's
edge but inside the GS guard band (0 and 1 go to a fast VU1 program that does **not** clip), 2 across the guard band
(the clipping program). Camera matrix at 0x2f1640; half angles 37.5 degrees sideways, 28.2 up and down; guard band
78.2 degrees; far plane 20000.

This matters for anything that draws a frame from another camera than the game's: things at the edge are missing,
and unclipped triangles that leave the GS's coordinate space wrap round into huge sheets across the screen.

### The camera's set-up, screen modes and field of view

`FUN_001296c0` builds the frame's projections and view matrices once a frame, from two things:

- **The screen mode**, a byte at 0x222a10 that the logic copies every frame from the game's options (`FUN_001a94a0`:
  options + 2). 0 is 4:3. **1 is a 16:9 mode of the game's own**: the picture is still 640x448, meant to be
  stretched sideways by the TV; the projection's height is multiplied by 448 / 360 and the side planes stay, so the
  view is as wide as at 4:3 with less above and below (half angles 37.4 x 23.3 degrees against 37.4 x 28.2). 2 changes
  only the shadow buffer's projection (not looked into). The 2D (HUD, menus, text) is drawn the same in every mode,
  so in mode 1 it comes out a third wider.
- **The field of view**, a float in degrees at 0x222a40 (75). The player's camera (`FUN_001c8f90`, called inside the
  set-up while 0x222a11 is 1) writes it every frame; the shadow volumes' test reads it too.

The side planes of the "in view" test and the guard band (0x201f58 to 0x201f77) are worked out from both, so
anything that changes the mode or the angle through these two places is followed by the game's own culling.

### Input

- `FUN_001d7350` runs the pads (0x1c0 bytes a pad at 0x4b6900; libpad's data for pad 0 at 0x4b6a00).
- `FUN_0015f540` builds the game's own pad state at **0x317230**: buttons held +0, newly pressed +8, the four sticks
  as floats from +0x0c (square dead zone of 30 of 127), then 12 pressures as floats from +0x1c.
- `FUN_001c4760(player, amounts)` turns it into 14 "amounts" by the control type and runs only while the player may
  act. The control type is `FUN_001a9450()` = the byte at `(*0x201E10) + 7`, asked only by the player's own code.
  Types 4 and 5: left stick moves and strafes, right stick turns and looks; the d-pad walks and strafes; L1/R1/L2/R2
  are the four swings; R1 draws and fires a gun, L1 puts it away.
- Buttons in play (`FUN_001c0e60`): cross = menu, circle = act, triangle = switch weapons, square = magic, start =
  use the shortcut item, select = pause.

### The player

`inner = *(player + 0x518)`. Useful offsets from `inner`:

| Offset | What |
|---|---|
| +0 | The eye (three floats) |
| +0x198 | Pointer to the view angles: pitch at +0x20 (clamped to -60..+35 degrees), yaw at +0x24 |
| +0x1c0 | The player's place (three floats; **y grows downward**; about 220 above the feet) |
| +0x510 | Pointer to the stats (ailments) |
| +0x516 | Attack count (a swing needs it above 0; it returns about 15 frames after a swing) |
| +0x51c | Weapon kind: 7, 8, 10-18 guns; 9 and 0x13 bow-like; the rest melee |
| +0x52f | Frames since the area began (the player is held still for the first 45) |
| +0x540, +0x544 | The two equipped weapons |
| +0x54c | The swing direction the game remembers (the same one twice is refused) |
| +0x555 | Weapon state: 0 at rest or put away, 3 gun out or bow drawn, 4 firing or swinging, 8 after a swing |
| +0x5ac | Turning speed factor (load, ailments, ground) |

Player update: `FUN_001befa0`. Movement on the ground `FUN_001c2db0`, looking up and down `FUN_001c27c0`, attacks
`FUN_001c1900` (melee `FUN_001c23e0`, gun `FUN_001c1a00`, bow `FUN_001c2190`).

**The game takes no attack of any kind while the equipped weapon's sounds are not loaded** (`FUN_0012c400(3)` = the
byte at 0x201ed7). If attacks do nothing, look there first; STAR logs when that byte changes.

Things that stop the player's input: 0x201ea0 set (an event), 0x201eb8 set (the game's own menu).

### Items

The game keeps **two** lists, and giving an item to the wrong one makes it invisible:

- What the player **carries** (the Item and Equipment menus): 4 bytes an item at the player's item record
  (`*(0x201e20)`) + 0xa0 + 4 x number; ten equipment slots as half words at +0x80.
- The **store**: 8 bytes an item at save data + 0x5c00. Save data = `*(0x201dc0)`.

Functions: `FUN_001cbed0(item, how many, durability)` gives into the hands; `FUN_001cbcd0(item)` the same for one
armour piece or weapon; `FUN_001cc0c0(item, 1)` = "may the player take one more"; `FUN_001a95a0(item, count)` puts
into the store; `FUN_001a9510(item)` takes out of it.

Definitions: 0x90 bytes each at `*(0x2022b0)` (half word +10: 0 stackable, 1 armour, 2 weapon; +0x20 weapon kind;
+0xc the number of its own magic effect). Numbers: 1-80 usable things, 100- helms, 200- armour, 300- gloves, 400-
boots, 500- bracelets, 600- amulets, 700- rings, 800-1009 weapons. **Enchantments are not rolled:** every enchanted
weapon or armour piece is an item of its own with its own number.

### Maps

The world is maps streamed in as the player walks, two loaded at a time (pointers at 0x201e88 / 0x201e8c; loader
`FUN_001b0020`). The word at 0x2022b8 is the map the player is in. An **area** is a map's number / 10. The game's
own list of its 42 maps is at 0x1f37b0.

**Places are counted from the middle of the map the player is in.** The world is moved when the player crosses into
the next map (`FUN_001b51f0`).

A loaded map's record (0x1e0 bytes): +0 its number, +0x134 pointers to its sections: 0 the map's parts, 1 things
(doors, shrines, chests), 2 creatures (0x54 bytes each), 3 people (format not worked out).

Jumping to a map uses the game's own "start play again from the saved place" (`FUN_0012c0a0`): write the map (save
data +0x2f) and place (+0x30, three 16-bit numbers), then set the words 0x201ea4, 0x201e98 and 0x201e9c to 1. The
restart reloads the player's record from the save data (`FUN_001c9bb0`), so copy the record into the save data first
or anything given since the last real save is lost. A jump into empty space stops the game: use a known place
(`kMapSpots` in `debug_menu.cpp` has one tested place per map).

The line test `FUN_001b3240(map, result, segment, layers, 0)` runs a segment against a map's collision (layer 2 =
floor, 0 and 1 = walls and slopes).

### Creatures

`FUN_001b43a0(map record)` is the keeper, every frame: for each record of the map's creature list, once the player
is near enough and it was not killed too often, it fetches the kind (`FUN_001a7d90`), loads its files and makes it
(`FUN_001a6c90`). Limits: **eleven kinds held at a time** (an unchecked twelfth would overrun), and a fixed number
of creature places.

To put a creature of any kind in front of the player, rewrite a record of the current map and let the keeper do the
rest (`askCreature` in `debug_menu.cpp`). The map's file is read anew when the player leaves and returns.

A creature's "do I notice the player" ends in `FUN_0013e610`: bit 4 of the byte at creature + 0x5b4 makes the answer
no. Twelve kinds kill a standing player within seconds when spawned next to them.

### Sound

One bank of creature sounds is loaded at a time: the **area's** (`se/m%03ds.mse`). `FUN_0012c4d0` swaps it when the
player's area changes. A creature of another area is silent unless its area's bank is loaded in place of the current
one, which silences the current area's own creatures and standing sounds meanwhile. Sounds are numbers below
0x2800; four bytes each at 0x222bc0; `FUN_00131640` starts one.

### Effects

A muzzle flash is not part of the gun: it is an effect. The weapon's animation event calls `FUN_001d1f20`, which
makes an emitter at a bone and never moves it again (the game leaves a shot's effect in the world). Emitters: 0x100
of 0xed0 bytes at 0x3407e0. Particles: 0x120 bytes each at `*(0x201fc0)`; each has a model's record or a sprite's.
Two traps met here: the bits that tell a sprite's record differ from map to map, and in some maps the particle
records are filled after the models are drawn.

### Text

`FUN_001875c0(f12 = x, f13 = y, f14 = size, a0 = text, a1 = 1 centred / 0 from x, a2 = colour)` draws a text.
`FUN_00195b10(index)` fetches one from a table. `FUN_001256e0` is sprintf.

Text tables (always in memory in play) have the shape: "STA ", count, 8 zero bytes, count x {number, offset of the
name, offset of the description}, then the texts. Items at `*(*(0x202160))`, creatures `*(*(0x202164))`, areas
`*(*(0x20215c))`.

The English patch's wording is kept everywhere. Two layout faults of the patch are corrected by setting
`text_fixes`: the Item Repair cost drawn on top of its label (`FUN_0019f050`; fixed in the draw hook), and a damaged
letter in four item texts (items 17, 301, 904, 968).

### Shadows

Only creatures and people cast real-time shadows; the scenery's are in its textures. They are **shadow volumes**
counted in a colour buffer, every frame after the scene:

1. The scene's depth is drawn into a 256x256 buffer (page 0x16e), another 256x256 buffer (page 0x15e) is the count.
2. About 2,000 untextured strips add and subtract in the count, depth-tested, drawn by VU1 program 0x678. Per
   triangle facing the light it draws a closed prism (the triangle, three sides, the far end).
3. Four sprites turn the count into a one-bit mask.
4. One sprite lays the mask over the picture (the picture times 0.375 where set).

Entry points: the shadow loop `FUN_0016c350` calls `FUN_0016ded0` then `FUN_00132a70`, which sends the piece's
shadow mesh and a 34-quad-word header (`FUN_001323c0`) and starts program 0x678.

Why they look the way they do, and what STAR's options do about it:

| What you see | Cause | Setting |
|---|---|---|
| Stepped, blocky edges | The mask is 256 pixels across a 640-pixel picture, and the depth passes through 16 bits | `sharp_shadows`: the two buffers are drawn at the picture's resolution and the depth is taken straight from the scene's depth buffer |
| A creature's shadow vanishes when it is right beside you | The GS cannot clip, and program 0x678 drops a whole prism when one corner is off screen. The game's visibility test `FUN_0016bd00` also sweeps the wrong way along the light | `near_shadows`: the dropped prisms are rebuilt on the PC, clipped (`shadow_volumes.cpp`) |
| Hard patches on a creature's own body that jump as it breathes | Self-shadowing from a single shadow light per room that does not agree with the shading, on low-polygon bodies | `self_shadows = off`: every draw is labelled with the object it belongs to, and a volume is not counted on its own caster |
| The same shadow two or three times (on a pillar's far side, on the ground behind it) | A volume is a long prism that passes through scenery; nothing stops it | `shadow_walls`: not counted on surfaces turned away from the light, nor behind scenery seen on screen |

## 5. STAR's features and how each is done

### Smooth motion (`smooth_60fps`, shown as "Framerate: Unlocked")

The game's logic stays at 30. For each game frame, extra pictures are drawn from the game's own drawing stream with
the camera and every object moved part of the way from the previous frame to this one, one per screen refresh
(`frame_double.cpp`, running on the VIF worker thread; the renderer keeps and presents them at their times).

- Objects are paired between frames by a hash of their vertex data, with rules that tell copies of one model apart.
  A wrong pairing sweeps an object across the screen for one frame: every pairing rule in the file exists because of
  a reported flicker.
- Texture uploads are repeated in every extra pass: the game loads different textures to the same place within one
  frame.
- The rate adapts: when a picture per refresh does not fit, every second or third refresh gets one. "Fit" allows
  1.3 frame times of work, because a picture missing now and then shows less than half the rate; so the rate also
  goes by what is really lost: when more than a fifth of the frames had a pass given up over a second, it steps
  down (evenly spaced pictures instead of four and a gap), and comes back only when the work's time at the rate it
  left has fallen by a sixth. Where the time goes: `PS2X_VU1_PROFILE=1` prints the host's time by VU1 program.
  In map-heavy places two programs take over 90% of it: 0x1b90 (the map's batches, some 350 a frame) and 0x4b0
  (models). Writing these two natively (`ps2_vu1_native.h`) would make every run shorter; not done.
- **A frame's passes run on helper threads (`runtime/ps2_pass_helpers.h`, since 2026-11-29).** One thread did the
  game's own run of a frame and every pass after it; where a run takes 8 ms, five do not fit in a frame of 33.
  Now each pass runs on a helper thread with a VIF1 and a VU1 of its own, and the worker hands their GIF packets
  on in the passes' order (a pass's packets when it is done and every pass before it has been, then its
  pictures' markers).
  - What a helper has of its own: a `PS2Memory` object that is only VIF1's registers and VU1's two memories
    (`ps2xNewVif1State`: no RAM; its constructor must leave the scratchpad's address alone, which is the whole
    process's), a `VU1Interpreter`, a `GifArbiter`. Before a frame's passes the worker copies the game's VIF1 and
    VU1 as its own run left them (the snapshot); each helper takes that before its pass. The game's VIF1 and VU1
    are not touched by a pass.
  - What had to become per thread: the owner labels' state in the VIF1 interpreter, the compiled code's copies
    of VU1's registers (`vu1NormShadow`), the choice of the compiled program for a micro memory (with the search
    behind one lock), the 2D filter's scratch list, and what `shadow_volumes.cpp` remembers of "what the
    renderer was told last": each run now tells it anew (`passRunSerial`), because the run before it in the GIF's
    order was made on another thread.
  - When: whenever there are helpers and two passes or more in a frame (a 60 Hz screen at 30 frames has one:
    as before, on the worker). How many helpers: half the PC's logical cores less one, 8 at most; 2 with six or
    seven cores, none below (`PS2X_PASS_THREADS=<n>`, 0 = the old way).
  - (From here to "Detached passes": the timing of 0.9.2, kept as `PS2X_PASS_DETACH=0`.) Each pass starts a spacing
    after the one before: as late as leaves all of them done at 95% of the frame's
    time, no more than a picture's time apart. A pass that starts later takes the mouse later (`lateCamera`'s
    lead): with 80% the lead in the hub was 32.5 ms against 26.6 on the worker alone; with 95% it is 28.3.
  - Checked: `PS2X_PASS_VERIFY=1` runs every pass on the worker as well and compares the GIF packets (thousands
    of passes, 0 differ); the self-tests 1 and 2, 4:3 and widescreen. Measured in the user's heavy place (a run of
    8 ms): 144 pictures a second where it was 72, a frame's work 16 to 29 ms where it was 40, the worker half
    idle; turning there with the pad, uneven hand-overs 3 to 9 of 2200 pictures against 760 on the worker alone.
    A pass takes less time on a helper than on the worker (2 to 4 ms against 4 to 8 in the same views).
  - **When a pass starts, with the mouse turning the view (the evening of 2026-11-29).** `lateCamera` takes the
    mouse as it was one lead before a picture's turn, the same lead for all pictures: the longest wait any of them
    has from its run's start to its turn. Passes started one after the other from the own run's end waited 15 to
    22 ms. Now a pass starts one lead before its turn and no earlier (`setPassStarts`; earlier only makes the lead
    longer, later would not show the mouse any later). Two kinds of pictures cannot choose their start, and
    their waits ARE the lead (`heldMs` in frame_double.cpp): the own run's (it starts when the frame arrives; its
    turn is the first refresh after the margin, up to a refresh's time later) and the frame's last pass or two,
    which must be done before the next job comes (the worker waits for the helpers, and the next own run waits
    for the worker). The margin with the mouse is the own run's time plus 6.5 ms (`STAR_OWN_ROOM_MS`; it was the
    own run, 1.2 passes and 5 ms, which a controller's frames keep: their pictures are the same whenever drawn,
    and the roomier timing loses fewer). Measured with a swinging test mouse at 144 Hz: the lead 22.1 ms in the
    hub where it was 28.1, 19.6 in the cave, 25.7 in the heavy place; pictures not ready for their turn 0 to 2 of
    4650. (Room 5 ms: lead 18, but 4 to 25 pictures of 4650 late; 8 ms: 21.4 and 2.)
  - How long a pass's picture takes is measured, not reckoned (`notePictureStart` on the worker, `notePictureReady`
    on the renderer's thread when the picture's marker has gone through, `pictureTimes`): about 8 ms in the hub
    with a pass of 6, about 5.5 in the cave. No pass starts later than that, twice the spread and 2 ms before
    its refresh. Two passes at a time each take a third longer (8 to 10 ms against 6), so they are started one
    after the other where there is time.
  - The last pass's limit is counted from when the game handed the job over (`currentJobQueuedNs`), not from when
    the worker got to it: it starts no later than 95% of a frame's time less 1.2 passes and a millisecond after
    that. With less room the next job was there first in 11 frames of 400 in the heavy place.
  - **What was left of the lead** was the own run's wait: its time, the room, and up to a refresh (the frame's
    arrival does not fall on the screen's refreshes). Everything in this block up to here is the timing of
    0.9.2, and still the way with `PS2X_PASS_DETACH=0`.
- **Detached passes (since 2026-11-30; `runtime/ps2_pass_helpers.h`, `setPassesDetached`).** No picture is the
  own run's any more and no pass is tied to its frame: every picture of a frame is a pass on a helper that starts
  one and the same wait before its picture's turn, also the frame's last ones, which now run while the game's next
  frame is already being worked on. That wait is all the mouse's lead is made of (plus 1.5 ms): 13.1 ms in the hub
  where 0.9.2 had 22.1, 11.1 in the cave (19.6), 14.0 in the heavy place (25.7), at 144 pictures a second.
  - **Who does what.** The worker takes the snapshot of VIF1 and VU1 BEFORE the job's own run (the state that run
    itself starts from; four snapshots by number, one per frame at work), copies the job's items, and hands
    both with the passes to a clock thread; then it does the own run and is free for the next job. The clock
    starts each pass at its time on a free helper (asleep until half a millisecond before, awake for the rest),
    calls `FramePlan::beforePass` right before (the mouse: `lateCamera`), in the passes' order across frames. A
    helper hands its pass's packets to the GIF stage itself, as one piece with the pictures' markers in it, when
    its number comes up (passes are numbered as they start).
  - **Pieces must not mix.** While passes are out or coming, the job's own run is gathered too and handed on as
    one piece (before: streamed 32 KB at a time while it ran; a pass's piece in the middle of it would change
    the GS's registers and texture memory under it). A job with nothing to do with passes while none are out
    streams as ever.
  - **The own run is not drawn.** Its piece starts with marker 10 where it started with 5: the renderer leaves
    out every draw until the run's end (`s_skip_own_run` in GSRendererHW.cpp; texture uploads and register writes
    are done, they are the state the next thing starts from). Nobody sees that picture, it was a sixth run over
    the scene in every frame, and the frame buffers now hold the last passes' pictures. `PS2X_PASS_OWN_DRAWN=1`
    draws it, and then markers 9 and 8 keep the game's own pictures in the two frame buffers (remembered by the
    buffer's place after the own run, put back after each pass: a frame's last passes come after the NEXT frame's
    own run, which went into the other buffer).
  - **Where the own run IS a picture** (nothing moved in the frame; a camera cut; the self-test): the worker holds
    that piece back until the passes still out from the frames before are handed on (they run at their times;
    the last is due before this frame's first picture), because the renderer's queue of kept pictures takes them
    in the order of their turns.
  - **The game's waits.** For `sync`, `pipelineBusy` and the vblank the worker is at rest once the own run is
    handed on. Of the GIF stage's work only an own run's piece counts as the game's while passes are out
    (`GifStage::ownQueued`). A full `sync` (a save state, a GS register write that is not the display's) has the
    passes not started yet left out and waits for the ones at work.
  - **The wait** (frame_double.cpp, where the passes' starts are planned): the upper edge of what a pass takes on
    its helper, plus the upper edge of the rest until its picture is ready in the renderer, plus a cushion. The
    edges go up quickly and come down a fiftieth with each picture. A single picture whose rest lies far above
    its edge does not move it (see the stalls below). The clock keeps its own edge of the passes' times, which it
    knows a frame sooner than the planner, and starts a pass earlier than planned when that says so: where the
    view turns towards more of the scene the passes take longer from one to the next (the heavy place, turning:
    14 pictures of 4640 too late without it, 1 with it).
  - **The cushion goes by the screen** (2 ms at 144 Hz, 1 at 120 and below, 3 at 240): see the next point for
    why a slower screen forgives more.
  - **The rate chooser** asks of detached passes only that the helpers can take them (a pass's time and a third
    against a picture's time and the number of helpers), not that a frame's work fits in a frame.
  - **The frame's first picture can no longer be the own run's**, so the margin (from the frame's arrival to
    its first picture's turn) is the wait and half a millisecond, with a controller as with the mouse. For a
    controller that is about what it was (own run, 1.2 passes and 5 ms).
  - Checked: self-test 1 in the cave and the heavy place, 4:3 and widescreen (every pass placed at the frame's own
    state equals the game's own picture: 0 different of 230 to 240); the mouse play regression equal to the
    release's; a controller's turn 3 and 4 uneven hand-overs of 2070 (0.9.2: 3 to 9); save states loaded in the
    middle of play, three times over; the game's menu opened and closed while turning; pretend 60 and 240 Hz;
    two helpers; none (`PS2X_PASS_THREADS=0`, the worker alone: as before).
  - With fast turns the pictures now run further ahead of what the game chose its scenery for (a shorter lead is
    more of the mouse's movement the game has not seen): the margins of the "in view" test are used up sooner.
- **On a real screen (three short visible runs, 144 Hz, `PS2X_PRESENT_STATS` + `tools/pacedelay.py`).**
  - A picture is planned to be handed to Windows a millisecond after a refresh and shows at the next. Handed over
    later it still shows there up to a point: presents 1.25, 1.74 and 2.98 ms after their time did, one 1.19 ms
    after did not (the graphics card gets the picture's draws with the present and has them still to do). One
    that misses shows a refresh late, and since every present stays for its hold, so does every picture after it,
    until one is left out to pull the row back (`KeptSlipFix`).
  - So a picture that would be presented later than 5 ms before its refresh is left out instead
    (`PresentPoll`; `PS2X_PCSX2_KEPT_LATE_OUT=0`, `PS2X_PCSX2_KEPT_LATE_GUARD_MS`): the same one picture, and no
    late row. In the pace log: `x`.
  - Rows also go late with every present handed over in good time, in 0.9.2's timing as well (once in 16 s there,
    the pictures ready 10 ms early): something outside the program. A late row is now pulled back after a
    sixteenth of a second (six refreshes at least) instead of a quarter (`PS2X_PCSX2_KEPT_SLIP_WAIT_MS`): 12
    pictures late where it was 40. Of 2400 pictures 1.4% were a refresh late in the last run; 0.9.2's timing in
    the same test: 1.8%.
- **Slow screens: the hand-over waits (since 2026-12-02; `presentBeforeMs`, `shiftNs`, `stallMs` in
  frame_double.cpp; the renderer's option `fd_offset`).** A picture is planned at a refresh and was handed to
  Windows a millisecond after it, to be shown at the next refresh: at 144 Hz 6 ms before it, of which some 5 are
  needed; at 60 Hz 16 ms before it, of which 10 were for nothing (measured at 59.94 Hz: from the present call to the
  picture on screen 18.7 ms). With detached passes a picture is now handed over 6 ms before the refresh it is for
  wherever that is later than a millisecond after the one before (60, 75, 100, 120 Hz; at 144 and up nothing
  changes), and its turn moves with it: the passes start later and read the mouse later, and a frame's first
  picture can come sooner after the frame's arrival (the margin less the shift), which a controller gains as well.
  The renderer is told the distance from the planned refresh to the hand-over (`fd_offset`) for its rule that leaves
  out a picture too late for its refresh and for pulling a late row back; the pace log's `k` lines carry it in the
  `interval` column (`tools/pacedelay.py` reads it). The cushion's "forgiveness" is now the hand-over's distance to
  the refresh less 5 ms, not the period less 6.
  - Measured at 59.94 Hz on the user's screen (visible runs): present call to screen 9.8 ms (was 18.7), every
    picture on its refresh, but with the stalls below about one picture a second left out: at 60 Hz a left-out
    picture is on screen for 33 ms in place of 17, a visible hitch.
  - So the hand-over gives way where pictures come, or would have come, too late (`stallMs`: how late a picture
    would have been without that room, plus 3 ms, up at once and down by half in about 25 s; stops over 12 ms are
    not counted, no room takes those). On the user's PC it settles at 6 to 7 ms: present call to screen 15.2 ms, 1
    picture of 3370 left out in a minute. A PC without such stalls keeps the whole gain.
  - `STAR_PRESENT_BEFORE_MS=<ms>` (-1: as before, a millisecond after the refresh).
- **The renderer's thread stands still for 3 to 10 ms about once a second on the user's PC** (`PS2X_GS_OP_LOG=3`
  prints every operation over 3 ms: always a single small draw packet). Not the GIF thread
  (`PS2X_GIF_CHUNK_LOG`), not a wait for the graphics card's fences (`PS2X_VK_WAIT_LOG`), not there with
  Direct3D 11 (`PS2X_PCSX2_API=d3d11`), and at the same phase of the PC's clock in runs minutes apart: so not
  something this program times, but something else on the PC that meets the Vulkan driver once a second. With
  the PC's hardware-monitoring programs closed (the kind that read the graphics card's sensors about once a second,
  such as MSI Afterburner, NZXT CAM or Rainmeter) they are gone (2026-12-02, 40 s at 59.94 Hz: the renderer's time
  over a pass at most 3.4 ms in 2051 passes, `stallMs` 0, present call to screen 9.4 ms, every picture at its
  planned refresh). Which program it was: not found out. These stalls are what makes a picture late now and then;
  0.9.2 had 10 ms of slack that hid them.
- **A write to a display register waits for the game's own run only (`gsPrivWriteOwnOnly`, ps2_memory.cpp).** The
  game sets its display (sceGsPutDispEnv) at the vblank where it swaps buffers, 27 to 33 ms after it handed the
  frame over. That write waited for the worker to be at rest: a pass not begun by then was given up ("the game
  waited for the worker" in the flight recorder's W lines), and the game's thread stood for 2 to 6 ms in most
  frames, until the pass at work was done, before it read its input and built the next frame. The registers are
  read when the field is taken and the passes are no part of the game's picture, so the write now waits like the
  reads do. A controller's turn in the cave: 3 and 4 uneven hand-overs of 2200 where the full wait had 9 and 9.
  `PS2X_GS_WRITE_OWN_ONLY=0`: the full wait.
- **The game's own run of a frame is the frame's first picture.** It is given a pass's patches before it runs, so a
  frame of five pictures costs five runs over the drawing stream, not six. This was first done for the mouse only;
  with a controller the sixth run did not fit in heavy scenes (5 to 7 ms a run) and the last picture of a frame was
  given up several times a second: a faint stumble that mouse aiming did not have (`STAR_PAD_OWN=0`: as before).
  The frame buffer the game is left with is then that first picture, not the frame's exact state.
  `STAR_SMOOTH_SELFTEST=2` checks the own run as a picture against the passes.
- **A picture must reach the renderer as soon as it is drawn.** The queue to the renderer's thread
  (`gs_threaded_backend.cpp`) hands a chunk over when 64 KB have gathered or at a vsync. The marker that says "keep
  this picture" is 32 bytes, so it used to wait for the next run's data, and the marker of a frame's last run for the
  next vsync: the picture was ready up to 12 ms after its turn, and on a real screen the whole row of pictures then
  stood one refresh late until one was left out to pull it back. Seen as a stumble in a steady turn, worst with a
  controller (two runs before a frame's first picture) and right after the view stops. A marker that ends a run is now
  published at once (`PS2X_GS_MARKER_PUBLISH=0`: as before). No still picture shows this fault: read the times, not
  the pictures (`tools/pacewhy.py`, `tools/paceruns.py`, `tools/ringlate.py`).
- **The self-test:** `STAR_SMOOTH_SELFTEST=1` places every extra pass at the frame's own state, so all pictures of a
  frame must be identical; `tools/selftest.py` compares them. Run it after any change to the passes.

### Low-delay mouse look (`mouse_live_view`)

The mouse is read about every millisecond, and each picture's camera is turned at the last moment to where the
mouse is. To keep pictures whole, the game's "in view" test is replaced while the mouse turns (`inViewHook`): the
view is widened by margins toward where it is turning, and each picture's camera is kept inside them. A turn too
fast for the margins costs delay, never a broken picture.

The player's own pieces (arms, weapon, muzzle flash) must turn with the camera or they slide. Which pieces are the
player's is **asked of the game** (`ownDrawObject`: the body's draw object, first-person models, equipped weapons),
not guessed from how things move. Guessing took three failed rounds.

### Reduced input lag (`late_input`)

The pad read is moved from the start of the frame to just before the logic, and the pad state is written fresh into
libpad's buffer at that moment. From a key going down to its frame being handed over: 79 ms on average before, 34
after. It falls back to the usual timing when a frame runs long.

### True analog aiming (`analog_aim`)

In the game, turning on the ground starts only past 40% stick and at a fifth of full speed; looking up and down has
one speed. The hooks on `FUN_001c2db0` and `FUN_001c27c0` read the raw stick and move yaw and pitch in proportion,
up to the game's own top speeds times the settings. Needs a control type that looks with the right stick.

### Reticle (`reticle`, `reticle_style`, `reticle_size`, `reticle_offset`; 2026-12-04)

The game has no reticle. With `reticle` on, a small mark is drawn over the middle of the picture while a gun is out
or a bow is drawn, and nowhere else. Contributed as pull request 4. Off unless the player turns it on, in every
preset, and on the Experimental page (the maintainer's choice at the merge: it is not the game as it was made).

- **When.** `readInputHook` (`game_fixes.cpp`, `reticleFrame`) looks at the weapon kind (player + 0x51c) and state
  (player + 0x555) every frame the player may act, for the pad and the mouse alike, and shows it for any state but
  0. Seen with guns: 1 being drawn, 3 out, 4 firing, 5 and 6 reloading, 0 put away; with a bow: 1 drawing, 3 drawn,
  4 shooting, 2 let down. That hook does not run in events or the game's menus, so the renderer drops the reticle a
  quarter of a second after it was last told; `stepHook` takes it away at once when the screen state leaves play
  (18) or 0x201eb8 (the menu) or 0x201ea0 (an event) is set.
- **The ranged kinds** (an item's definition, half word + 0x20; read from the game's tables with an F8 dump):

  | Kind | Weapons | Automatic look | Below the middle at fov 75 |
  |---|---|---|---|
  | 7 | Super Blackhawk, S&W No. 2 | dot | 0 |
  | 8 | Derringer | dot | 0 |
  | 9 | Wood Bow, Courtesy Bow, Pit Tanu, Quest, Pierce-All (all bows) | dot | 12 |
  | 10 | Government M1911, Model 14 Nambu | dot | 0 |
  | 11 | M3 Super 90 | empty circle | 0 |
  | 12 | SSG69 | none (a scope of its own) | 0 |
  | 13 | Grenade Launcher | cross | 0 |
  | 14 | Flintlock Gun | dot | 0 |
  | 15 | Ingram M11 | empty circle | 0 |
  | 16 | RPK | empty circle | 0 |
  | 17 | AR-15, M14 | dot | 0 |
  | 18 | Panzerfaust | cross | 0 |
  | 19 | Catapult Bow, Blaze / Frost Falconry (crossbows) | dot | 6 |

  `kReticleWeapons`. The looks are the contributor's choice (the Grenade Launcher's and the Flintlock Gun's were not named
  and were chosen to match). Every kind was checked in play (2026-12-04); weapons of one kind share their look and
  their place (the variants of a weapon are items of their own of the same kind). `reticle_style` = auto uses them; cross, dot, circle (with a dot) or ring (empty) is
  the same look for every weapon. `reticle_size` (25-300%) scales every measure about the middle point, lines
  included (down to a pixel).
- **Where shots land.** Guns: in the middle, checked in play with kind 10 against a wall up close and far off (a
  fixed angle off the view would show at both distances, a shot leaving from the gun below the eye only up close;
  neither showed), and with every other gun, the Grenade Launcher included. Bows shoot a little below the line of sight: a bow's arrows
  fly true 12 game pixels below the middle at field of view 75 and fall after that, a crossbow's bolts 6, so the
  reticle marks where they fly true. Those are angles (about 1.65 and 0.83 degrees): `reticleDrop` works out the
  pixels for the field of view set, pixels75 x tan(37.5) / tan(fov / 2) (the vertical half angle is
  atan(0.7 x tan(fov / 2)), and widescreen keeps it). The crossbow is the least sure: its bolts may leave a hair to the
  right of the middle (a couple of screen pixels at 3x), and its 6 may want refining; not corrected yet. `reticle_offset` (the Debug page, Testing; game pixels of 448,
  positive lower, 0 by default) moves it for every weapon on top of that, for a player who finds otherwise.
- **How.** The option `reticle` of the renderer (`Bridge.cpp`; "off", or "<look>,<offset>,<size>"): `DrawReticle` in
  `HostStubs.cpp`, beside the swing arrow's `DrawSwingMark`, drawn with ImGui over the present rectangle at each
  picture shown, light over a dark outline. The middle of that rectangle is the camera's axis at any field of view,
  in widescreen and under the CRT filter; with `mouse_live_view` the picture's camera is the mouse's newest, which
  the reticle follows as the picture does. Like every overlay it is not in renderer snapshots.
- `STAR_RETICLE_LOG=1`: each change of weapon kind and state, the look and the drop (the first 2000).
- **The F8 key** (with the Debug tools on) writes the RAM dump and then closed the program once during the VU1 trace
  that follows it (2026-12-04, not looked into); the dump was whole. The table above came from such a dump: the
  items' names at *(*(0x202160)), their definitions at *(0x2022b0) + 0x90 x number.

### Mouse and keyboard, and rebinding

While the keyboard or mouse was used last, the game is told control type 4; the controller keeps the player's own
type. The mouse's buttons become the game's buttons in `mouseKeysPlay` (`game_fixes.cpp`), with waits so a click is
not lost while the game cannot take it.

Controls are rebindable (`bindings.cpp`, lines `bind_<action>` in the settings file). Actions on one PS2 button
become player 1's key bindings in the runtime, so they work in the game's menus; gun, bow and swing actions are read
by the mouse code. A recorded regression of scripted clicks in all three swing styles guards this code: see
section 8.

### Controllers the program does not know (`pad_map.cpp`)

SDL knows most controllers as gamepads, with named buttons; those play with the fixed layout in `main.cpp`
(`kBindings`) and cannot be remapped: the game's own control types are the way to choose what a button does. A
controller SDL has no mapping for (many generic USB ones) arrives as a raw joystick with numbered buttons, axes and
hats, and pressed nothing before. For those only, the launcher's Gameplay tab offers "Set up its buttons": each
button and stick of the PS2 controller is given one of the controller's own (click a row and press it, or go through
all in order). A stick's row takes an axis and binds both of its directions.

- The settings file keeps it as `joy_device = <name>` and `joy_<button> = Button 3` / `Hat 1 North` / `-Axis 2`.
  The lines are only written once a controller has been set up. One set-up is kept.
- At start each becomes a runtime binding (`SDL-0/Button 3`) added to player 1's, beside the gamepad's and under the
  same device number.
- `ps2_host_input::setRawJoystickName` tells the runtime the controller's name. Numbered elements are then read
  from joysticks of that name only (a wheel or flight stick beside it presses nothing), a press on it makes it
  player 1's controller as a gamepad's button does, and it is player 1's from the start when no gamepad is there.
- A trigger that rests at one end of its axis is judged against where it rested when the set-up began, and in play
  counts from half way.
- There is no vibration on these controllers.

It can be tested without the hardware: `PS2X_TEST_JOYSTICK=<name>` attaches a virtual unmapped joystick (16
buttons, 6 axes, 1 hat), pressed by script in the launcher (`STAR_LAUNCHER_JOY`) and in play (`STAR_JOY_TEST`,
whose `[joy]` lines tell what the game's pad read).

### Shader warm-up

Taken from God Hand: Rearmed. Every pipeline the renderer builds is noted in `shadercache_pcsx2/star_warm_vulkan.bin`
(`star_warm_dx11.bin`); at the next start whatever the caches lack is built on worker threads before play, instead of
stalling the first time each effect appears. A list shipped as `resources/gs_warm/<api>.bin` would do the same for a
first run (`tools/gs/warm_merge.py` merges lists). A first one is shipped since 0.9.1: 189 pipelines learned on
one graphics card in an evening's play, so it is far from everything. Entries carry a hash of the graphics card's
features, so a list only helps cards with the same features. `PS2X_GS_WARMUP=0` switches it off.

### The launcher and the settings table

`options.cpp` holds every setting once: its name in the file, where it shows, wording, choices, default, and what
each preset sets. Add a setting there and both the launcher and the F2 menu can show it. The default of every
setting is the STAR preset's value, so a fresh install starts on that preset. The program and the launcher read
the file the same way (`options::withFallbacks`): the file's lines; the table's default for a setting without a
line; and for a file from before 0.9.2 that names a preset, that preset as it is now (see "Presets" below).

Pages and sub-tabs (2026-12-02): Graphics, Gameplay, Experimental and Debug, the same in the launcher and the F2
menu. Graphics and Debug show their options in sub-tabs; there a setting's section is written `"<sub-tab>"` or
`"<sub-tab>/<heading>"` (`options::subTabs`, `subTab`, `heading`): Graphics has Picture, Shadows and Effects (the CRT
filter under Effects, with a CRT heading), Debug has Bug Reports and Testing. The launcher draws them from the table;
the F2 menu's pages (`settings_menu.cpp`) are written out and follow the same order. Trilinear and 16x anisotropic
filtering are settings of the Picture tab (`trilinear_filtering`, `anisotropic_filtering`; before, test switches of
the F2 menu that were not saved).

### Widescreen and field of view (`widescreen`, `fov`; since 0.9.2)

- **Widescreen** is the game's own mode 1: `screenModeHook` answers 1 for the options' screen byte, and the renderer
  is told to show the picture at 16:9 (`aspect`). It is told once a frame where the game draws its 2D layer
  (`stepHook` at `FUN_00189f40`, game_fixes.cpp), for every screen but the opening movie: the game's 2D screen state
  4, its only movie file, a 4:3 film (the movie sends no drawing jobs, so the frame doubler cannot be the one to
  tell). The picture has as many pixels as before. Only 16:9; other shapes would need the projection's own factor
  changed (`FUN_001294a0`'s arguments).
- **The 2D screen states** (the word at gp - 0x7e80): 1 and 3 the logos, 4 the opening movie, 5 and 6 the title,
  9 the memory card check, 11 the load list, 13 the options, 18 play, 20 to 22 the pause menu's pages, 39 loading.
  Two tables of routines by state: 0x1f2930 (a first drawer: the title's picture for 5 and 6, `FUN_001dce70`; the
  same under the title's menus for 9, 11, 13, `FUN_0018e980`; none in play) and 0x1f2880 (the state's own drawer).
- **The title's picture fills the wide screen.** It is a layout of sprites: a backdrop of two pieces side by side
  (512 and 128 wide, each the screen's height), the logo, the menu. The game's side marks the batches of that first
  drawer as "backdrop" (kind 2 of the batch marks below), and `wide_hud.cpp` leaves the x of full-height quads as
  it is, which spreads them over the whole width, and makes them a third taller about the screen's middle: the
  picture keeps its shape and loses an eighth at the top and at the bottom. Everything on it stays in the middle
  like a menu. `STAR_WIDE_BACKDROP=stretch`: a third wider instead; `=off`: the picture in the middle.
- **The loading screen** (state 39, `FUN_0018e270`: the face and NOW LOADING on black) is marked like the HUD, so
  its pieces stand at the wide screen's right edge.
- **The view keeps its height.** The game's mode cuts the height by 448 / 360, so with widescreen on the field of
  view is widened until the height is the same again (75 degrees become 87.4, `scaleFov`): more at the sides,
  nothing lost above and below. This costs what a 116% field of view costs.
- **The 2D keeps its shape (`wide_hud.cpp`).** The HUD, menus and texts all come out of one VU1 program (0x3c30, its
  XGKICK at 0x3c50) as triangle strips with z = 0x10; the full-screen passes come out of the same program as single
  large triangles with z = 0. A filter on PATH1 (`ps2x::vu1hooks::setPath1Filter`) brings every x of the 2D layer
  to three quarters of its distance from the screen's middle, so menus and texts keep their layout in the middle
  4:3 of the screen. The HUD's batches are brought towards their own screen edge instead (the row along the top
  and what begins in the left half to the left, the rest to the right), so the HUD stays in its corners. Left
  alone: pieces wholly off the screen (drawn into GS memory as textures) and a single piece as wide as the screen.
  `STAR_WIDE_HUD=0`: the 2D as the game sends it (stretched, as on a PS2).
- **The 2D still ends at the game's screen edges (`cutQuad`).** The menus park pieces beside the screen and slide
  plates in from there; brought towards the middle, what lay beyond the 4:3 edge stood in the free space at the
  sides (a plate's far end, a stray scroll bar). For everything but the HUD's batches, each quad (four vertices of
  the strip) that lies wholly beside the screen stays where it is, and one that lies mostly beyond an edge (a thing
  parked there with a corner showing) is cut at the edge, its texture's place (UV or ST, the qword in front of
  each vertex) cut with it. A plate that only reaches over the edge with its end keeps the end: cut off, it
  showed a straight edge in the middle of the picture (the title's NEW GAME). `STAR_WIDE_QUAD_LOG=1` lists the
  batches that reach beyond the right edge.
- **The game's own SCREEN RATIO option and the setting are one switch (`optionsApplyHook`, game_fixes.cpp).** The
  game's options are a block of 16 bytes (the pointer at 0x201e10; +2 = the ratio: 0 = 4:3, 1 = 16:9, 2 =
  16:9(LB), a letterbox for 4:3 screens; +0 brightness, +1 the sound mode, +3 vibration, +4 / +5 the volumes, +7
  the control type, +8 the move effect). Every frame `FUN_0018a200` copies the block into a working copy at
  0x4a1070 (`FUN_0018e460`), runs the screen state's routine (state 13 is the options screen, `FUN_0018eae0`; its
  SCREEN SETTING page `FUN_0018f0d0` changes the working copy), and copies it back (`FUN_0018e450`). At that last
  step: if the page ran this frame and the ratio is no longer the block's, the player has changed it and the
  setting follows (16:9 = on, the other two = off; saved like a change in the F2 menu); otherwise the working
  copy is made to say what the setting says, so the game's screen shows it and a loaded save does not change it.
  A player who chose 16:9 in the game's options used to get the game's anamorphic picture in the 4:3 window (the
  first GitHub issue). `STAR_RATIO_LINK=0`: the two apart; `STAR_RATIO_TEST=<frame>:<ratio>`: as if set in the game.
  The pause menu's list: ITEM, EQUIPMENT, DATABOOK, LOAD GAME, OPTION; OPTION's: SOUND SETTING, SCREEN SETTING
  (MOVE EFFECT, SCREEN RATIO, BRIGHTNESS), CONTROLLER SETTING, QUIT GAME.
- **Which batches are the HUD's is told where they are made (`game_fixes.cpp`, `batchHook`).** The game draws
  its whole 2D layer in `FUN_00189f40`, which calls a drawer by screen state (the word at gp - 0x7e80: 18 play, 20
  the pause menu, 21 items, 22 equipment; tables at 0x1f2930 and 0x1f2880). Play's drawer `FUN_0019a8b0` draws two
  things: first the message line (`FUN_0018aca0`: a dialogue's text, a pick-up's; the record at 0x4a0f54), which
  is NOT the HUD's and stays in the screen's middle, then the HUD's elements (`FUN_0019a920`: the bars, the row of
  souls or ammunition, the figure, their numbers). While the elements are drawn, a VIF MARK (0x7D01) goes into the
  frame's packets in front of each batch that `FUN_00181420` flushes, and the VIF interpreter hands it on for the
  one VU1 run that follows (`ps2x::vifmark::batchKind`: MARK 0x7D00 + the kind, 1 = the HUD's, 2 = a backdrop
  picture). "Running" is told by function ENTRIES only: a guest
  function can be left half-way and taken up again, so code after a call is no reliable end. A rule by position
  alone failed twice: the pause menu has pieces in the same corners, and the game's menu flag (0x201eb8) is set
  for some frames while the HUD is still or again on the screen (it jumped to the middle for a third of a
  second). (The first person's arms and weapon and the weapon's picture beside the figure are MODELS, drawn by
  `FUN_001b37f0` through `FUN_0016ef70`: right in the game's 16:9 mode by themselves.) `STAR_HUD_LOG=1` prints the
  state, its drawers and the marked batches' boxes; `2` also every 60th frame's drawing steps in order
  (`STAR_HUD_WATCH=<hex>,...` adds functions' entries to that); `STAR_HUD_MARK=0`: no marks.
- **The game's 2D lists and its packets (needed for anything put into the frame's packets by hand).** The 2D is
  collected in two lists and flushed by `FUN_00181420`: quads (0x48c4b0, 0x90 bytes each, how many at gp - 0x7b04;
  the adders `FUN_00182080` and `FUN_00181680` flush by themselves when the texture changes or 16 are waiting)
  and text glyphs (0x48db60, 0x20 bytes each, how many at gp - 0x7ab0; queued by `FUN_00188010`, turned into quads
  with their shadows by `FUN_00187b20`). Packets: `FUN_00154a80(n)` gives n quad words of the piece in the making
  (0x2f1990 its beginning, 0x2f1994 the place reached, 0 = none open) and `FUN_001549d0` closes the piece: a DMA
  "next" tag after it, and the layer's last tag (layer + 0x18; the layer is chosen by `FUN_00154700`) pointed at
  it. The GS register packets (`FUN_001545d0` ... `FUN_001544c0`) take the piece to BEGIN with them: with something
  open in front of one, the layer's last tag is taken for the open thing's first quad word, and everything put
  into the layer after that is lost. That is how a dialogue's text and the whole HUD vanished in widescreen: a
  mark's quad word left open before a batch that turned out empty, and `FUN_00187b20` (a flush, then a register
  packet) right after it. So a mark is written only when the flush has quads to send, and closed at once, a
  piece of its own.
- **Field of view** multiplies the game's value: before the camera's set-up, and again right after the player's
  camera has written its own (`cameraUpdateHook`, which checks that the function ran to its end). It applies to
  every camera of that kind, events included. The setting (`fov`, Gameplay) is in degrees across a 4:3 screen, 55
  to 110, 75 being the game's own: the factor is setting / 75. The launcher and the F2 menu show the degrees
  across the screen as it is (`options::viewText`): the same number at 4:3, and the widened one in widescreen (75
  shows as 87, 90 as 102).
- Cost, measured in the cave (a heavy scene), 144 pictures a second: 116% (= widescreen) +4% of a run's CPU time,
  130% +15%, 150% +22%, the same at every resolution; the graphics card 1.2 ms a picture at 3x and 2.5 ms at 6x,
  up to 17% more at 130-150% and 6x.
- `STAR_FOV_LOG=1` prints the mode, the angle written and the game's side planes once a second;
  `STAR_PATH1_LOG=<seconds>` what every XGKICK place sends (primitive, vertices, box) from that time on.

### CRT filter (`crt_filter`, `crt_lines`; 2026-12-02)

- A present shader of its own, `ps_filter_crt` (`resources/shaders/vulkan/present.glsl`; the same, translated, in
  `dx11/present.fx`), in PCSX2's TV shader slot: `GSConfig.TVShader` 8 to 14 are its looks 1 to 7
  (`GSRenderer.cpp`, `TvShader`), so all three present paths draw it (the kept pictures, a vsync's own,
  `PresentCurrentFrame`). The look and the number of lines go in the present constants' spare lanes
  (`DisplayConstantBuffer::SetCrt`, set by `GSDevice::SetCrt`). The settings: `crt_filter` = off / tv / trinitron /
  jvc / pvm / ikegami / scanlines (`options::crtLook` gives the renderer's number, the option `crt`; look 2, a plain
  monitor, was taken out at the user's word and draws as 3),
  `crt_lines` = 224 / 448 (the option `crt_lines`, `pcsx2gs::g_crtBold`); both live in the F2 menu.
- It follows the game's lines, not the screen's rows: `s_crt_lines` is the display's height in PS2 lines (448; a
  `[crt]` line in the log when it changes), halved by `crt_lines = 224`. PCSX2's own TV shaders do not: its
  scanlines darken every other row of the window, its Lottes shader mixes the window's size with a fixed 640x480.
- Per screen pixel: the four game lines around it (each the average of its source rows, three taps; the
  neighbours across at +-`hoff` game pixels, weight `hside`: softer or crisper), a beam whose width grows with
  brightness (crt-geom's profile), taken at three heights inside the pixel (a box filter: a screen with few pixels
  per line shows fainter lines, not bands); glow (eight taps); the set's colours; then the phosphor mask at the
  screen's own pixels. The light the gaps and the mask take is given back, so a flat field keeps its brightness (a
  dark game), and bright parts roll off from 0.8 instead of clipping.
- 448 lines on a 1080p screen are 2.4 rows a line: sharp lines beat with the rows, in bands about 12 rows apart (the
  row pattern's depth swings between 76 and 85%, and the lines run together where a line's edge falls on a row's
  middle); 224 lines are even everywhere (80-89% throughout). Hence the option, 224 by default (the user's choice).
  At 1440p and 4K, 448 is 3.2 and 4.8 rows a line.
- Masks from the set's pitch: triads across a 4:3 picture, so screen pixels a triad, and the nearest pattern the
  screen can show (2 pixels: magenta and green; 3: red, green, blue; 4: and a gap; 6: each colour twice), fainter by
  how much finer the real pitch is (a 0.25 mm grille on 1080p is 1.4 pixels a triad: the 2-pixel pattern at 68%).
  The previews looked purple in a scaled-down view: the 2-pixel pattern aliased by the scaling. Measured at full
  size the colours are right (the PVM look's mean colour equals the unfiltered picture's).
- The looks (`crt_look` in the shader). Specs from crtdatabase.com and Ikegami's TM20-20/TM14-20 brochure:

| Look | Glass | Mask | Lines and edges | Colours |
|---|---|---|---|---|
| 1 TV | curved | slot, 3 px a triad at 1080p | soft (neighbours at 0.35 px, 25%), glow 12% | as the game |
| 3 Scanlines | flat | none | beam only | as the game |
| 4 Sony KV-27FS120 | flat (FD Trinitron WEGA, tube M68LNH050X) | aperture grille; pitch not published, about 0.75 mm taken (finer than the curved Trinitrons) | crisp edges: its velocity modulation cannot be turned off (-5%), glow 10% | a cool white (gains 0.95 / 1 / 1.12: toward the 9300 K of home sets) |
| 5 JVC D-Series (AV-27D302 / 305) | curved (111 degrees) | slot 0.87 mm | "very sharp", its default sharpness rings (-10%), glow 12% | Standard mode's cool white, "reds overblown" (reds +10%) |
| 6 Sony PVM-14M2U | curved across only (a Trinitron's cylinder) | aperture grille 0.25 mm | 600 TVL; a narrow beam | D65 |
| 7 Ikegami TM14-20R | curved | dot-trio shadow mask 0.31 mm, black matrix | 700 TVL at centre; aperture correction (+6 dB at 2.5 MHz: -4%) | SMPTE-C ("ASP standard": R 0.630/0.340, G 0.310/0.595, B 0.155/0.070) as a matrix onto sRGB, D65 |

- Cost: the JVC look (curve, glow, slot mask) at 1920x1080 took the graphics card from 1.19 to 1.27 ms a picture
  (a current high-end graphics card, 144 a second, `PS2X_PCSX2_GPU_LOG=1`).
- The F2 menu's change goes through `SetOption("crt")` and the renderer's live options (`compat/Bridge.cpp`), which
  apply only when a field they compare differs: the TV shader was not among them, and is now.
- Tests: `PS2X_PCSX2_CRT=<0-7>` and `PS2X_PCSX2_CRT_LINES=224|448` set the look and the lines;
  `PS2X_WINDOW_SIZE=1920x1080` with `PS2X_PCSX2_PRESENT_DUMP_SHADED=1` saves the pictures after the present shader, as
  a 1080p screen gets them; `PS2X_PCSX2_SET_AT=<field>:<key>=<value>` changes a renderer option mid-run as the F2 menu
  does. Both shaders were checked to give the same picture (`PS2X_PCSX2_API=dx11`).

### The launcher's update (`update.cpp`, `update_win32.cpp`)

- **The check:** one HTTPS GET (WinHTTP) of GitHub's `releases/latest` for the repository named in `update.h`, on a
  thread, as the launcher opens (`check_updates = off` in the settings file, or the Updates tab, stops that). The
  tag's numbers are compared with `star::kVersion` (`play_log.h`): **keep `kVersion` equal to the release tag**, or a
  fresh release offers itself as an update for ever.
- **The download:** the release asset whose name ends in `-windows-x64.zip` (so name the zip that way), only from
  the project's own release downloads. Its size and the SHA-256 GitHub publishes for the asset are checked.
- **Unpacking:** the zip container is read in `update.cpp` (stored and deflated entries, CRC checked, no path that
  leaves the folder); inflate is `tinfl` from the miniz that libchdr already brings into the runtime.
- **Putting it in place:** each file of the zip replaces the program's by renaming the old one (`<name>.star-old`)
  and moving the new one in. Windows lets a running `.exe` and a loaded `.dll` be renamed but not overwritten, so
  no helper program or script is needed. `STAR.exe` goes last. If any step fails every rename is undone. The
  program then starts itself again with `--updated <old version>`; that start (and every later one that finds an
  `update` folder) deletes the renamed files (`cleanUp`).
- **What is never written:** `STAR settings.ini` when there is one, and anything under `memcards`, `mc0`, `mc1`,
  `states`, `logs`, `cache`, `shadercache_pcsx2` (`playersOwn`), whatever a zip holds. The release zip holds none of
  these in the first place (`tools/package.py`).
- **Testing it** (`STAR_UPDATE_API`, `STAR_UPDATE_AS`, `STAR_LAUNCHER_UPDATE`): serve a `latest.json` and a zip from
  `python -m http.server` on 127.0.0.1, copy a build into a folder with some saves in it and start it there. A
  launcher test (`STAR_LAUNCHER_SHOT`) asks nobody unless `STAR_UPDATE_API` is set (`real` = GitHub itself).

### The Debug page

Always there (since 2026-12-02; `settings_menu.cpp`, `drawDebugPage`), in sub-tabs: Bug Reports (the F1 recorder),
then, with `debug_menu = on`, the debug tools, and Testing (the `debug_menu` switch and the renderer's test switches,
which are not saved: in-between pictures moving objects, screen sync, downscale by averaging). The tools
(`debug_menu.cpp`, `drawDebugTool`): Location Teleport (saved spots, then every map), Item Spawner (into the carried
list), Creature Spawner (where the view meets the ground). They call the game's own functions from the game thread.
`STAR_DEBUG_PAGE_FIRST=1` opens the menu's Debug page first, `=2` on its Creature Spawner tab.

## 6. Known issues

- **Creature self-shadows are wrong in the game itself.** `self_shadows = off` hides them; a true fix was tried
  twice and withdrawn (a depth offset moves with the camera; "lit side only" made little difference).
- **"Shadows stop at walls" only knows scenery that is on screen.** A thin streak can remain.
- **A second monitor with another refresh rate:** the pacing asks Windows for the compositor's (primary) screen. A
  window on a second monitor with a different rate is paced to the wrong grid.
- **The first run stalls briefly** (0.5-0.8 s in the first seconds, and the first time each effect appears) while
  shaders compile. Later runs use the cache, and build what it lacks before play (the shader warm-up, section 5).
- **Very fast flicks** (from about 380 degrees a second): the view's speed dips for two or three frames mid-flick.
- **In-between pictures leave out** 2D effects the game projects itself and texture animation; those step at 30.
- **Menu and movie animation stays at the game's own rate.** Only 3D scenes get in-between pictures.
- **Spawned creatures:** killing one and spawning again, saving with one, and carrying one into the next map were
  not tested. A creature of another area is silent unless its sounds are loaded in place of the area's.
- **The F1 recorder** writes about 250 MB per catch (512 uncompressed pictures at 480x360) into
  `logs/pictures_<n>` under the working folder. The setting `record_keep` (5 by default) deletes the oldest.
- **People (NPCs) cannot be spawned:** their record format was not worked out.
- The IPU can hold more unconsumed input than its register can state while a command waits (logged once a run; no
  loss seen in the movies).

## 7. Hard limits

- **Game logic is 30 a second and cannot simply be doubled.** The frame time is an inline constant in dozens of
  places. Smoothness comes from extra pictures, not from faster logic.
- **About one frame of picture delay is built in.** The game sends a frame's drawing one frame after reading its
  input, and an in-between picture lies between the frame before and this one. The mouse view escapes this; walking,
  clicks and weapon switching do not. Handing the frame to the renderer as soon as it is built would need the play
  loop reworked.
- **One extra picture costs about one more run of the whole frame** through the VU1 interpreter (2-6 ms). Heavy
  scenes on fast screens get every second refresh.
- **The game culls for its own camera.** Any picture from a camera turned further than the margins allow would lack
  scenery or wrap triangles. This bounds how far ahead of the game a picture's view can be.
- **Only one version of the game is supported**, by hash. Every hook address would have to be found again for any
  other build.
- **Vulkan only** for the shadow options (the DX11 path has stubs).

## 8. Testing without a screen

Most of STAR was built by an assistant that cannot see the screen or press a key. The method that worked:

1. **Reproduce from a save state** of the player's, with their settings, by scripted input.
2. **Take pictures from inside the renderer**, never from the screen, and compare them with scripts.
3. **Measure before and after.** A fix is not done until a number or a picture says so.
4. **Ask the game.** Where the game knows a thing (which pieces are the player's, which object a draw belongs to),
   read it from the game rather than inferring it.
5. **Test in more than one map,** and where the player actually plays. Two "fixes" worked only in the one scene
   they were tested in.

A run is hidden with `--hidden`, capped with `--seconds <n>` (exit code 124), and takes `--iso <path>`. Hidden runs
do not read the settings file (unless `STAR_TEST_SETTINGS=1`) and play on a copy of the memory cards.
**Test output piles up fast** (uncompressed pictures): delete it when a test is done.

Switches used most (environment variables; hundreds more are named in code comments):

| Switch | Use |
|---|---|
| `PS2X_STATE_LOAD_AT=<field>:<file>`, `PS2X_STATE_SAVE_AT` | Start a run from a save state |
| `PS2X_PAD_SCRIPT="<field>v:<button>:<fields>,..."` | Scripted pad (`up`, `circle`, `lleft`, `rx<n>` ...) |
| `STAR_KBM_TEST=<from>-<to>:<dx>:<dy>:<buttons>:<wheel>,...` | Scripted mouse and (bits 8+) keys, per game frame |
| `STAR_LIVE_TEST=<x>:<y>[:<from>:<to>[:<swing>]]` | A steady or swinging test mouse in real time |
| `STAR_KBM_LOG=1` | What the mouse code added to the pad each frame |
| `STAR_RETICLE_LOG=1` | The weapon kind and state as they change, whether the reticle shows, its look and drop |
| `PS2X_PCSX2_SNAPSHOT_DIR`, `PS2X_PCSX2_SNAPSHOT_EVERY` | Renderer snapshots (BMP; `tools/bmp2png.py`) |
| `PS2X_PCSX2_PRESENT_DUMP=<folder>:<first>:<last>` | The pictures exactly as presented |
| `PS2X_PCSX2_PRESENT_DUMP_SHADED=1` (+ `PS2X_WINDOW_SIZE=<w>x<h>`) | Those pictures after the present shader (the CRT filter), window-sized |
| `PS2X_PCSX2_CRT=<0-7>`, `PS2X_PCSX2_CRT_LINES=224\|448` | The CRT filter's look and lines |
| `PS2X_PCSX2_SET_AT=<field>:<key>=<value>` | A renderer option changed at a field, as the F2 menu changes it |
| `PS2X_PCSX2_GPU_LOG=1` | The graphics card's time per picture, once a second |
| `PS2X_PCSX2_RING_SAVE_AT=<seconds>:<folder>` | An F1 catch in a hidden run |
| `PS2X_PCSX2_PACE_LOG=<file>` | When every picture was ready, due and presented (`tools/pacewhy.py`, `paceruns.py`, `pacecheck.py`) |
| `STAR_REFRESH_HZ=<rate>` | Pretend a screen of that rate |
| `STAR_SMOOTH_SELFTEST=1` | The self-test of the extra passes |
| `PS2X_CALL_WATCH=<hex value>` | Every call whose arguments hold that value: finds the functions that handle a thing |
| `PS2X_CALL_WATCH_FN=<hex function>` | The first calls of a function with their arguments |
| `PS2X_GS_RENDERER=native` + `PS2X_GS_TRACE=<tick>:<count>:<file>` | A list of every draw of a frame |
| `PS2X_GAME_MENU_OPEN_AT=<ticks>`, `STAR_MENU_PAGE_FIRST=<page>` | Open the F2 menu by itself on a page |
| `STAR_SETTINGS=<file>` | Another settings file, so a test never touches the player's |
| `STAR_TEST_ELF_POKE=<hex address>:<hex byte>,...` | The game's program changed as it is read: the refusal and its `[disc]` lines |
| `STAR_UPDATE_API=<url>`, `STAR_UPDATE_AS=<version>`, `STAR_LAUNCHER_UPDATE=1` | The update: ask a test server, take itself for another version, click Update by itself |
| `STAR_LAUNCHER_SHOT=<png>` (+ `_PAGE` 0-4, `_SUBTAB`, `_SCROLL`, `_PRESET`, `_SET`, `_CONTROLS`, `_BIND`, `_PAD`, `_JOY`, `_SHOT_AT`) | Pictures and actions in the launcher |
| `PS2X_TEST_JOYSTICK=<name>[\|<name>]` | A virtual controller SDL does not know (several: in that order) |
| `STAR_JOY_TEST=<from>-<to>:<kind>:<index>:<value>,...` | Its buttons (kind 0), axes (1) and hat (2) by script, per game frame; `[joy]` lines |
| `STAR_DEBUG_TEST=<frame>:give:<item>:<n>,<frame>:go:<map>:<x>:<y>:<z>,<frame>:creature:<kind>` | The Debug page's actions by script |

The play log is the first thing to read in any report: a `[stutter]` line for every late vblank says where the
time went, the `controls (...)` line lists the bindings in use, and the start of it names the graphics card, its
driver and the screen. The program writes it itself (`src/star/play_log.cpp`) to `logs/play_last.log` next to
STAR.exe whenever its output is not already taken by a script or a test, keeps the three runs before, stops at 20 MB
and prints file names without their folders (logs get posted in public; a folder can hold a person's name). Keep
that rule when adding a log line: `star::logName(path)`.

The F1 recorder (`record_pictures`) keeps the last few seconds of pictures; F1 writes them with `settings.txt`
(every setting as it was at that moment: the log only has the start's), `list.txt` and `frames.txt` (per game frame:
the pictures' ids, the camera, every object and how it was paired). For a flicker
seen once, that folder is the evidence: `tools/ringsteps.py` finds the odd pictures.

**The mouse regression.** Before changing `mouseKeysPlay`, record a baseline: scripted clicks from a state with a
gun in hand, in each swing style, with `STAR_KBM_LOG=1`; keep the `[kbm]` lines. After the change the lines must
match. The run repeats exactly, so any difference is yours.

Traps in testing:

- Run timing-sensitive tests one at a time: parallel runs slow each other and the real-time test mouse shows steps
  five times too large.
- Judge the evenness of motion only from runs without picture dumps: the dumps make frames arrive unevenly.
- Sort numbered picture files by number, not as text.
- A snapshot shows the game's buffer; the F2 menu and overlays are drawn after it and cannot be pictured this way.
- An inline shell here-document mangles backslashes and quotes; write scripts to files.

## 9. Settings and defaults

`STAR settings.ini` sits next to the program. Every line is `name = value`; the launcher and the F2 menu rewrite
lines in place and keep the comments. `tools/stage_settings.sh` stages the file for a commit with every value at its
default, so a developer's own values never go into git; keep its list in step with the defaults in
`src/star/options.cpp` and `src/star/bindings.cpp`, and with the entries of `src/star/pad_map.cpp` (a controller's
set-up is staged empty).

`check_updates`, `disc_image`, `preset` and `custom` are the launcher's own lines, not options of the table.

Presets (Original, Remastered, STAR) are defined by the `presets` column of the options table. The launcher keeps
the chosen one in `preset =`; any change of any setting makes it Custom. Since 0.9.2 Remastered has no
self-shadows and STAR has widescreen. A settings file from before 0.9.2 (it has no `widescreen` line) that names a
preset is read as that preset is now: until then the launcher wrote `custom` as soon as a value left its preset,
so a named preset means the player chose it. A file of the player's own settings keeps every line, and
widescreen, which it does not have, is off for it.

An option newer than a settings file (no line for it: `reticle` in a file of 0.9.3) takes the value of the preset the
file names, so the preset still holds and shows as chosen; in a file of the player's own (`custom`) it takes the
program's own value, the STAR preset's (`options::withFallbacks`).
