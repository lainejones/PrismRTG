# Driver development and submission: the technical reference

This is the contract between PrismD and a board driver, and the process
for getting a driver into PrismRTG. [writing-a-driver.md](writing-a-driver.md)
is the short, step-by-step version; read that first. This document is
the one to come back to for *why* and *exactly what*.

## 1. What a driver is, and is not

PrismD owns screens, bitmaps, drawing, the pointer, the display database,
cybergraphics and the Picasso96 API. A driver owns one kind of board:
where it is, how to set a mode and point the scan-out at VRAM, and -
optionally - its blitter, sprite and memory quirks. A driver never sees a
screen, a layer, a RastPort or an application.

Two kinds exist:

* **Native drivers** (`src/drv_picasso2.c`, `src/drv_zz9000.c`, yours)
  talk to registers. This document is about these.
* **Adapters** (`src/drv_p96.c`, `src/drv_uaegfx.c`) put an existing
  Picasso96 `.card` or UAE's RTG behind the same interface. They are
  selected by hand (`BOARD=P96`, `BOARD=UAEGFX`) and are not a model for
  a new native driver.

## 2. The pieces

| Piece | Where | Role |
|---|---|---|
| The interface | `src/prismboard.h` | `struct PrismBoard`, `struct PrismMode`, `enum PrismFormat`, the `PBF_*` flags, `driver_probe()` / `driver_retain()` |
| Operations | `src/boardops.h`, `src/boardops.c` | `struct PrismOps`, `struct PrismSurface`, `enum PrismResult`, `board_bpp()`, `board_defaults()` |
| Module glue | `src/driver_module.c`, `src/driver_module.h` | the executable's `main()`: handshake with PrismD, probe, wait, stop |
| Loader | `src/driver_loader.c` | `driver_open()`, `driver_scan()`, `driver_close()` in PrismD and PrismTest |
| Template | `src/drv_template.c` | a complete driver with every TODO marked; `-DTEMPLATE_FAKE` makes it a board of fast RAM |
| Build | `tools/mkdriver.sh NAME sources...` | one module: `driver_module.c` + your sources + `boardops.c`, `-DDRIVER_NAME="NAME"` |
| Tester | `tools/prismtest.c` (`PrismTest`) | a driver on its own: mode, pattern, blitter check |
| Kit | `out/pkg-check/PrismCheck` | `tmpltest`, `p96test`, `PrismBench`, `vramcheck`, `prismdiag`, `prismstate` on a running PrismD |

A driver is one source file, `src/drv_<name>.c`, and (if it needs them)
headers of its own. Its public symbols are `driver_probe`,
`driver_retain` and, for PrismTest-style static use, nothing else: keep
everything `static`.

## 3. Naming and loading

* The module file is `NAME.driver`; `NAME` is upper-case letters and
  digits, 32 at most, no `/ : \`. It is what `BOARD=NAME` uses.
* PrismD looks in `PROGDIR:Drivers/NAME.driver` first (a build run from
  its own drawer), then `LIBS:Prism/NAME.driver` (installed). At boot
  PrismD is `C:PrismD`, so installed modules are used.
* With the board on Auto, PrismD tries `PICASSO2`, then `ZZ9000`, then
  every other `.driver` in those two drawers in directory order
  (`driver_scan`), except `P96` and `UAEGFX`. A probe that finds no board
  must return FALSE quickly and quietly: on Auto, every installed driver
  runs its probe at each boot.
* `$VER: NAME.driver <version> (<date>)` is in every module
  (`driver_module.c` writes it from `DRIVER_NAME`), so `Version` reports
  it.

## 4. The runtime model

A module is an AmigaDOS process (`CreateNewProc`, 16 KB stack) started by
PrismD with the request address as its argument. Its own C runtime and
library bases (`GfxBase`, `ExpansionBase`, `UtilityBase`) are opened by
`driver_module.c` before `driver_probe()` runs. The process then waits
on a message port until PrismD stops it, so every function pointer the
probe put in the `PrismBoard` stays valid.

**Callbacks do not run in the driver's process.** They run in whatever
task called into PrismD: an application drawing, Intuition opening a
screen, PrismD's own tick task. Therefore, inside any callback:

* No `Wait()`, no DOS calls, no `printf` (the driver's stdio belongs to
  its own process; `driver_probe` and `modeReady` are the exceptions,
  they run in the driver process and may print diagnostics).
* No allocation that can fail silently mid-operation; allocate in the
  probe.
* The PrismD lock (a SignalSemaphore) is held by the caller for every
  callback except `checkMode` and `bytesPerRow`/`ops->pitch`, which are
  pure functions of their arguments. The lock serialises drawing, VRAM
  paging and mode changes, so a callback never runs concurrently with
  another callback. Shared command structures (a mailbox) still need
  `Forbid()`/`Permit()` if an interrupt or another driver path touches
  them.
* A callback may take as long as the hardware needs, but it is in the
  caller's time: a `waitBlit` that spins for a second freezes the
  application. Bound every hardware wait (`for (n = 0; n < LIMIT && busy; n++)`)
  and report a timeout as a failure rather than spinning forever.
* **A callback runs on the caller's stack**, which can be a 4 KB Workbench
  or input.device stack already deep in Intuition and layers. Keep a
  callback's own frame under about 150 bytes: no buffers or tables as
  local variables (make them static - the board lock serialises the
  callbacks - or allocate them in the probe). `sh tests/stack_audit.sh`
  measures every chain from PrismD's patches down through the drivers'
  hooks and fails above 1,536 bytes; the host test suite runs it. (A
  1.9 KB frame in PrismD's own text drawing crashed Kickstart 3.1 at boot
  during the 1.1 beta 4 work; it had been one register away from it since
  beta 3.)

Who calls what:

| Callback | Called from | When |
|---|---|---|
| `driver_probe` | the driver process | once, at load |
| `checkMode` | PrismD at start (mode list), PrismPrefs' Test | no lock, no hardware |
| `setMode` | the task opening/showing a screen; PrismD at start | lock held; the board may be showing another mode |
| `modeReady` | PrismD's task, after the first `setMode` | lock not held; the only place after the probe that may print |
| `setDisplayStart` | screen show, double-buffer swap, compositor | lock held; may precede the first `setMode` |
| `setPalette` | `SetRGB32`/`LoadRGB` callers, screen show | lock held |
| `setSwitch` | screen show/hide, PrismD start and quit | lock held |
| `waitVBlank` | `ChangeVPBitMap` (double buffering) | lock held; with `PBF_VBLANK_FREE`, from `WaitBOVP` too and never with the lock |
| `setSplit` | the compositor, each step of a screen drag | lock held; optional (from 1.3) |
| `setBands` | the compositor, every tick of a screen drag; before `setSplit` | lock held; optional |
| `saveState`/`restoreState` | PrismTest only | before/after borrowing the board |
| `fillRect` ... `drawLine`, `ops->*` | any drawing task | lock held (quick paths hold `Forbid` instead - the same exclusivity) |
| `waitBlit` | any task about to touch VRAM with the CPU | lock held |
| `cursorImage/Show/Move` | PrismD's tick task | lock held; `Move` up to 50 times a second |
| `shutdown` | PrismD's task at quit | after the last screen closed |
| `driver_retain` | the driver process | after PrismD said stop; return, or park forever |

`driver_retain` exists for adapters that claimed something they cannot
give back (UAE's card context). A native driver returns from it; its
process then ends and PrismD can be started again.

## 5. The board

Filled in by `driver_probe`:

| Field | Required | Meaning |
|---|---|---|
| `name` | yes | shown everywhere a board is named |
| `configDev` | no | the autoconfig node (PrismTest uses it to recognise a ZZ9000; NULL is fine) |
| `regs` | no | register window, for the driver's own use |
| `vram` | yes | 68k address of VRAM offset 0 |
| `vramSize` | yes | bytes PrismD may use; stop short of anything the firmware keeps there |
| `formats` | yes | `PF_BIT()`s of the layouts the board scans out |
| `flags` | - | `PBF_*`, below |
| `maxWidth`, `maxHeight` | yes | the largest mode |
| `priv` | - | the driver's state |
| `setMode`, `setDisplayStart` | yes | |
| `checkMode`, `setPalette`, `setSwitch`, `waitVBlank`, `shutdown` | no | defaulted by `board_defaults()` |
| `ops` | no | the blitter (section 7) |
| `fillRect` ... `drawLine`, `waitBlit`, `blitMax*` | no | direct hooks (section 7) |
| `cursorImage`, `cursorShow`, `cursorMove` | no | with `PBF_HW_CURSOR` |
| `bytesPerRow` | no | row padding by bytes per pixel; `ops->pitch` when it depends on the exact format |
| `saveState`, `restoreState` | no | |
| `modeReady` | no | |

Flags:

| Flag | Set by | Meaning |
|---|---|---|
| `PBF_HW_CURSOR` | driver | the three cursor hooks work; without it PrismD draws a software pointer |
| `PBF_BLIT_32` | driver | fills and text take 4-byte pixels (32-bit modes accelerated) |
| `PBF_LINE_SHORT` | driver | `drawLine` costs less than a short CPU line (a line engine behind a few register writes): PrismD hands it every unclipped solid line longer than 6 pixels instead of 40 |
| `PBF_SHADOW` | driver | VRAM is not CPU-addressable in the normal way: PrismD keeps a fast-RAM copy of every bitmap and uploads changed spans through `ops->write` (section 8) |
| `PBF_BANKED` | driver | the CPU window is banked; byte-range transfers only |
| `PBF_REINIT` | driver | the driver's memory pool must be rebuilt for a new mode: PrismD releases VRAM before `setMode` |
| `PBF_VBLANK_FREE` | driver | `waitVBlank` may run in any task, in several at once and beside any other call: `WaitBOVP` on a PRISM screen then waits for the board (section 9) |
| `PBF_ACCEL_BROKEN` | PrismD | an operation failed: CPU from now on |
| `PBF_SOFTWARE` | PrismD | blitter off in PrismPrefs |
| `PBF_PRESENT` | PrismD | the compositor reuses scan-out; direct hooks stand down |

**VRAM is a byte array that PrismD manages.** Every bitmap PrismD puts on
the card lives at some offset; offsets are what the driver gets in every
call (`dst`, `src`, `offset`, `setDisplayStart`). PrismD pages bitmaps
in and out of VRAM to make room (a 2 MB card holds a few screens), so the
same bitmap can be at a different offset later - but never while it is on
display, while a program holds a `LockBitMap` on it, or in the middle of
an operation. A driver must not remember offsets between calls, except
the display start it was last given.

Pixel formats (`enum PrismFormat`) name the bytes as the 68k sees them in
VRAM: `PF_RGB565BE` is `RRRRRGGG GGGBBBBB`, `PF_RGB565LE` the same two
bytes swapped (PC order), `PF_BGRA32` is B,G,R,A and so on. Offer the
formats the board scans out natively; PrismD never converts on the way
to VRAM. Colours passed to fills, lines and text are the pixel bytes in
that order held in a `ULONG` (an 8-bit pen is the pen; a 16-bit pixel is
its 16-bit value; a 32-bit pixel its four bytes).

## 6. Modes

PrismD builds its mode list at start from PrismPrefs' slots: eleven
fixed sizes (640x400 ... 1280x1024, 320x200, 320x240, 960x540, 1920x1080,
1440x900), four of the user's own (CUSTOM1..4), then seven larger fixed
sizes (1280x800 ... 2560x1440, off until switched on) - in that order,
since a slot's number is in its ModeID - times five depths (8, 16, 24,
32, 15), each with a refresh rate or 0 for the driver's default. For each
slot it picks the board's format for that depth (16-bit takes only 565, 15-bit only
555, big-endian first; 24 and 32 are distinct: a board with only 32-bit formats gets no
24-bit modes) and calls `checkMode`. What `checkMode` accepts is offered
as a `PRISM:` screen mode; what it refuses is simply absent. The mode's
ID is fixed by its slot, so refusing one never renumbers the others.

`checkMode(b, m)`: pure. Return FALSE for anything the board cannot show
(size, format, refresh). Fill `m->bytesPerRow`: the pitch PrismD will lay
the screen's bitmap out with. Pad it as the hardware needs; PrismD
handles any pitch >= width * bytes per pixel. The default accepts any
size up to `maxWidth` x `maxHeight` in one of `formats` with unpadded
rows, which suits a board whose firmware takes a size and times it
itself.

`setMode(b, m)`: program the board. It may be called while another mode
is on display and while VRAM holds live bitmaps; nothing in VRAM may be
disturbed (a board that must clear or reorganise memory on a mode change
is a `PBF_REINIT` + `PBF_SHADOW` board). Return FALSE and PrismD shows
nothing rather than a broken mode. The display start last given applies
to the new mode.

Modes below 640x400 (320x200, 320x240) are usually shown pixel-doubled;
that is the driver's business, PrismD only asks for the size.

## 7. Drawing

PrismD draws on the CPU unless the driver offers better. Two layers:

**`PrismOps`** (`boardops.h`), the general path. `fill`, `copy`,
`expand` (1-bit template to colour, i.e. text), `line`, `planar`
(planar source to chunky destination), `pitch`, and the memory hooks of
section 8. Each gets `PrismSurface`s: `offset`, `pitch`, `width`,
`height`, `format`, `bpp`, `allocation` and `flags` (`PSF_VRAM`), with
rectangles already clipped and a non-zero size.

`ellipse` (optional, from 1.6; a later member, so it is called only
through `BOARD_CAN`) draws DrawEllipse's outline, which DrawCircle also
uses, solid in one colour: centre, radii and a clip rectangle inside the
surface. Only the dots in that rectangle are drawn, while the centre and
the rest of the ellipse may lie outside it. The dots must be exactly
those of `ellipse_walk` in `src/ellipse.h`, which is graphics.library's
own midpoint ellipse, so the board's result matches the CPU's and the
ROM's. Complement and partial write masks never reach the driver; PrismD
draws those dots itself.

`pattern` (optional, from 1.6, called only through `BOARD_CAN`) fills one
clip rectangle of a `RectFill` with an area pattern: the pattern's rows
(a power of two, 1 to 256 words, bit 15 the leftmost pixel), the bit and
row of the rectangle's first pixel inside the pattern (`xoff` < 16,
`yoff` < rows), and the pens as for `expand`, opaque (JAM2) or
transparent (JAM1). PrismD has applied INVERSVID to the rows already;
complement and partial write masks never reach the driver. Without it
PrismD hands such a fill to `expand` as a template band of up to 32 rows,
one band at a time, so a board that can repeat a pattern itself saves a
clip pass and an upload per band. A rectangle the driver declines is
drawn the old way.

`blend` (optional, from 1.6, called only through `BOARD_CAN`) blends a
rectangle into the destination with one alpha for the whole rectangle:
`ProcessPixelArray`'s tint today, fades and blits with a global alpha
later. The source is another surface of the destination's format (the
rectangles never overlap) or, with a `NULL` source, one colour given as
`0x00RRGGBB`. Alpha is 1 to 254; 0 and 255 never reach the driver, and
neither does an 8-bit surface.

The pixels must be the CPU's, to the bit, so that a picture looks the
same on every board and the drawing checks pass with and without the
operation:

1. Take the pixel's red, green and blue as 8-bit values. A 5-bit channel
   `v` becomes `(v << 3) | (v >> 2)`, a 6-bit one `(v << 2) | (v >> 4)`.
2. Per channel: `(d * (255 - alpha) + s * alpha) / 255`, rounded to the
   nearest (`blend1` in `src/div.h`).
3. Store the top 5 or 6 bits of the result. The unused or alpha byte of
   a 32-bit pixel stays as it is.

A board that blends by another rule (alpha out of 256, or in 5-bit
channels) declines, and PrismD draws it on the CPU.

Results:

| Result | Meaning | What PrismD does |
|---|---|---|
| `PR_DECLINED` | nothing written | draws it on the CPU |
| `PR_DONE` | finished, pixels in VRAM | nothing |
| `PR_RETRY` | failed part way, engine stopped, the operation disabled itself | redraws on the CPU (when safe) and keeps the other operations |
| `PR_FAILED` | engine wedged | redraws on the CPU (when safe), `PBF_ACCEL_BROKEN`, CPU from now on |

"When safe": a fill, text or line can be replayed; a copy that overlaps
itself cannot (the source is half moved), so decline anything the engine
might fail on rather than failing it. Decline is cheap and exact: use it
for every pitch, size, alignment or format the engine cannot encode.

Return only when the pixels are in VRAM, *or* provide `waitBlit`, which
PrismD calls before the CPU reads or writes VRAM and before the
software pointer draws. A driver with an asynchronous engine must
provide it.

**Direct hooks** (`fillRect`, `copyRect`, `copyBetween`, `expandRect`,
`drawLine`), the fast path. PrismD's inline paths call them for small
blits that fit `blitMaxBytes` (bytes per row), `blitMaxRows` and
`blitMaxPitch` (0 = unlimited), without the surface layer: on a 68030
the extra call levels cost about a third of a small blit. They have no
result code - they must succeed for anything within the limits, so set
the limits to what the engine encodes. Everything else goes through
`ops`. Add these after `ops` works, with the same checks.

`drawLine` must produce PrismD's own pixels (see `line_solid` in
`render.c`): one step along the longer axis per pixel, the shorter axis
at `round(i * S / L)` with halves rounded up. PrismBench's line check
compares every pixel with the CPU; a blitter with a different rounding
rule should decline lines.

`expand` / `expandRect`: rows of `(w + 7) / 8` bytes, `mod` bytes apart,
bit 7 of a row's first byte is pixel x. Set bits get `fg`; clear bits
get `bg`, or stay as they are when `transparent`.

## 8. Memory the driver owns

Linear boards need none of this: `vram` is the frame buffer, PrismD
reads and writes it directly. For boards where that is not true:

* `ops->read(b, s, offset, buf, count)` / `ops->write(b, s, offset, data, count)`:
  byte-range transfers between CPU memory and device memory, with the
  driver doing bank switching or aperture moves. With `PBF_SHADOW`,
  PrismD keeps every bitmap in fast RAM, draws there, and uploads only
  the spans that changed; accelerated operations are followed by a
  read-back of the destination rectangle so the shadow stays exact.
* `ops->allocate(b, surface)` / `ops->release(b, offset)`: the driver's
  own VRAM pool, when alignment or placement rules are stricter than
  PrismD's first-fit. PrismD checks the returned offsets and tracks
  every live allocation; it owns eviction.
* `PBF_REINIT`: with `PBF_SHADOW`, PrismD releases every device
  allocation before `setMode` so the pool can be rebuilt for the new
  format; application pointers stay stable because they point at the
  shadows.

The compositor (screen dragging, picture-in-picture) sets `PBF_PRESENT`
while it reuses a screen's VRAM for the composed frame; the direct hooks
stand down and nothing a driver does changes.

## 9. Pointer, switch, blanking, state

* **Cursor:** `cursorImage(b, img, rgb)` gets a 64x64 byte image (0
  transparent, 1-3 the colours in `rgb`, three R,G,B triples) and is
  called when the image or its clipping changes; `cursorMove(b, x, y)`
  with `x, y >= 0` (PrismD shifts the image for negative positions);
  `cursorShow(b, on)`. Set `PBF_HW_CURSOR` only when all three work in
  every mode the board offers; a cursor that is wrong in one mode is
  worse than the software pointer, which costs a few percent.
* **Switch:** `setSwitch(b, TRUE)` shows the board's picture,
  `FALSE` the Amiga's own, for boards with a pass-through. PrismD calls
  it with FALSE at start (so the native display stays up until a
  PrismRTG screen opens), on every change of the front screen, and at
  quit. A board without a switch leaves it NULL. A board that drives an
  external switch through other hardware (CIA lines, a serial port) does
  that here.
* **Monitor power:** `setPower(b, level)` for POWERSAVE (optional, from
  1.1 beta 8): 0 on, 1 picture off with the syncs running, 2 standby
  (HSYNC off), 3 suspend (VSYNC off), 4 off (both). A board that can only
  blank treats 2-4 as 1. PrismD calls it with the lock held and no blit
  running, 4 when the idle time runs out and 0 on the next input, or the
  level a program asks for (`SETVC_DPMSLevel`: 2, 3 or 4, one after the
  other without a 0 between); while
  dark it keeps the board's `setDisplayStart` and `setPalette` calls to
  itself and wakes the board before any `setMode` or `setSwitch`. Leave it
  NULL unless the hardware really blanks: PrismD then shows a black palette
  (256 colours) or a cleared bitmap, which works on any board. The Cirrus
  driver sets SR1 bit 5 and GRE bits 1-2 (cirrusfb's way), except on the
  Picasso IV.
* **Vertical blank:** `waitVBlank` returns when the next blank starts.
  Used for tear-free double-buffer swaps; NULL means swap at once. Set
  `PBF_VBLANK_FREE` if it needs no lock: PrismD then releases its own over
  the wait, so others go on drawing, and programs that call `WaitBOVP`
  wait for the board instead of the chipset's beam. Best is a driver that
  sleeps until an interrupt. A wait that polls a register keeps the CPU
  busy, and must not disturb the other calls by it: on a VGA core, reading
  the input status ($3DA) resets the attribute flip-flop, in the middle of
  a `setMode` perhaps.
* **Split display:** `setSplit(b, top, bottom, line)` (optional, from
  1.3; a member after `opsSize`, so older drivers leave it NULL) scans
  lines 0..line-1 out from VRAM offset `top` and the lines from `line` on
  from `bottom`; `line` 0 ends the split (PrismD sets the display start
  again). Screen dragging uses it whenever both screens are in VRAM with
  the same format and pitch: a drag step is then this one call instead of
  composing a frame. Return FALSE for what the board can't do - PrismD
  falls back to composing. A VGA-style line compare restarts at VRAM 0
  (the Cirrus driver: CR18, CR07 bit 4, CR09 bit 6), so it refuses any
  `bottom` but 0 and PrismD moves the screen behind there first. The
  ZZ9000 driver uses the firmware's SetSplitPosition, which takes any
  offset; it applies the line at the next blank but the offset at once,
  so ending a split keeps the last `bottom` rather than writing 0.
* **Bands:** `setBands(b, bands, count)` (optional, a member after
  `setGamma`) is for a display that can scan several bitmaps out one above
  the other, each with its own pitch, format and palette. PrismD then drags
  screens with it instead of `setSplit`: of different depths too, each in
  its own colours, and with the screens behind pulled down as well, up to
  `PRISM_BANDS_MAX` (3) of them seen. `struct PrismBand` gives whole lines
  of the mode, from the top down, without overlap; lines no band covers are
  black; the last band is the front screen's. It is called at every tick,
  so compare with what is on display and return early. An 8-bit band's
  `palette` holds 256 colours as 0x00RRGGBB, gamma applied: load them when
  the pointer or `paletteLoad` differs. NULL is the palette `setPalette`
  loads. Return FALSE, with nothing changed, for what the board can't show:
  PrismD tries `setSplit`, then composes. `count` 0 ends it (PrismD sets the
  display start again), and so does a `setMode`; until then keep a
  `setDisplayStart` for later. With `overlaySet` as well, a video layer stays
  on the board during the drag, on a screen behind too: it comes cut to the
  lines that are seen of its screen, source and destination, and goes over
  every band. With a colour key it is only asked for on the front screen.
* **Gamma:** `setGamma(b, hundredths)` (optional, a member after
  `setSplit`) takes GAMMA= in hundredths when it is not 1.0, once, after
  the first `setMode`. A board that can curve its output at scan-out
  returns TRUE and applies it while it shows a PrismRTG screen, at every
  depth; PrismD then loads its palettes as they are. `setSwitch(b, FALSE)`
  gives the Amiga's video back what the board had before. Return FALSE (or
  leave it NULL) and PrismD curves the palettes instead, which reaches
  256-colour screens only. The ZZ9000 driver uses the firmware's output
  gamma (`REG_ZZ_GAMMA`) on BlitterStudio firmware that reports the boot
  gamma (config key 40, newer than 2.9.1).
* **State:** `saveState`/`restoreState` snapshot whatever another RTG
  system left on the card, so `PrismTest` can borrow a board from a
  running Picasso96 and hand it back.
* **Shutdown:** power-on state, or at least the Amiga's video. Called
  once, after the last screen closed, before the module is stopped.

## 10. ABI and versions

Three numbers guard the module boundary:

* `PRISM_DRIVER_ABI` (`driver_module.h`): the request/handshake protocol, 4.
* `PRISM_BOARD_ABI` (`prismboard.h`): the `PrismBoard` contract, 3.
* `PRISM_OPS_ABI` (`boardops.h`): the operation table, 1.

From 1.1 beta 8 these are frozen (driver-modules.md has the rules): the
structures only grow at their end, with optional members, and a layout
signature covers the frozen members. The practical rule: **a module keeps
working with every later PrismD of the same three numbers**, so a driver
distributed on its own survives PrismRTG updates. A driver newer than the
PrismD it is loaded by is refused ("doesn't fit this PrismD"). Drivers in
the repository are still rebuilt and shipped with each release; one kept
elsewhere, like a third-party card's, no longer has to be.

When adding to the interface yourself: put new members after `opsSize` in
`struct PrismBoard` (or at the end of the other three), make 0 / NULL mean
"not supported", call a new operation only through `BOARD_CAN`, and leave
`driver_board_layout()` alone. Only a change an older driver cannot survive
bumps `PRISM_BOARD_ABI`.
## 11. The testing ladder

Each rung is a reason to stop and fix before the next:

1. `sh tools/mkdriver.sh NAME src/drv_name.c` builds without warnings.
   (`-Wall` is on; the host suite also builds everything with `-Wextra`.)
2. **Optional but valuable:** a host fixture under `tests/` that
   `#include`s the driver and checks its `ops` decline/accept rules and
   address arithmetic with fake registers (`cirrus_limits.c`,
   `zz_surfaces.c` are the models); `sh tests/architecture.sh` runs it
   under vamos with no Amiga.
3. `PrismTest BOARD=NAME DEPTH=8`, then 16 (and 24/32 if offered), at
   two or three sizes, with PrismD **not** running. The pattern must be
   right: hue bars, a grey ramp, a checkerboard, a label. Wrong colours
   = wrong format; shear = wrong pitch; a stripe of garbage = the
   display start or a clipping limit.
4. `PrismTest BOARD=NAME BLIT` at each depth: every byte of the fills and
   copies must match the CPU.
5. `Run >RAM:PrismD.log C:PrismD BOARD=NAME LOG`, open a `PRISM:` screen
   from ScreenMode. Then the PrismCheck kit on that screen: `tmpltest`
   at 8, 16, 24/32-bit (every line "0 wrong"), `p96test` (0 failed),
   `vramcheck`, `PrismBench MODEID=...` (its exactness lines "0 wrong",
   and the speed figures to put in the submission).
6. Real programs: Workbench, a Shell, MultiView on a picture, IBrowse or
   AWeb, a game that uses cybergraphics (Doom ports), screen dragging
   with `DRAGGING=ON`. Watch the PrismD log for driver failures.
7. Hardware. A driver that has only run in an emulator is marked
   "emulation only" until someone confirms it on the real board.

Keep the outputs: `PrismTest` and `PrismD.log` texts, the PrismBench
figures, a photo or screenshot of step 3. They go with the submission.

## 12. Submitting a driver

**Licence and provenance.** PrismRTG is GPL-3.0-only; a contribution is
GPL-3.0 or later, or compatible. A driver is written from hardware
facts: data sheets, register references, the board's own open firmware
or GPL drivers (the ZZ9000 and Z3660 sources are GPL), measurements on
the board. Nothing from a closed driver - not its disassembly, not its
constants copied without a public source. Say where the facts came from
in the file header.

**What a submission contains:**

1. `src/drv_<name>.c` (and headers), with a header comment: the board,
   the chip, what works, what is not implemented, where the register
   facts came from, your name.
2. The build line: `$(eval $(call driver,NAME,src/drv_name.c))` added to
   the `Makefile` under "loadable board drivers", and `NAME` in the driver
   list in `tools/mkpkg.sh` so the package carries it.
3. Detection: the board's autoconfig manufacturer/product in
   `tools/prismsetup.c` (`DETECT`, the installer's greeting and the
   `PrismCard` number) and `tools/prismprobe.c` (marks the board as
   drivable).
4. Docs: a row in the table in `docs/cards.md`, a line in the README's and in
   `dist/ReadMe`'s board list, and - for a board with quirks worth recording - `docs/<board>-hw.md`
   in the style of `zz9000-hw.md` / `cirrus-picasso2-hw.md`.
5. Test evidence: the ladder's outputs, and one line saying what it was
   tested on (board revision, firmware, CPU, emulator version or real
   machine).
6. Credit: your name as you want it in the README's Credits
   and `docs/credits.md`, the package ReadMe and the release notes.

**How:** a pull request on [GitHub](https://github.com/lainejones/PrismRTG)
(or on the Forgejo mirror) with those files, or the driver file plus the
notes by any other channel if a PR is not your thing - it will be
committed under your name either way (`git commit --author`). A partial
driver (mode set working, no blitter yet) is a fine first submission:
say so, and it ships as a CPU-only driver until the rest arrives.

**What the maintainers do with it** (so nothing is forgotten; also the
checklist for drivers written here):

- [ ] review against sections 4-9: no DOS/Wait in callbacks, bounded
      waits, every decline case, offsets never cached, `waitBlit`
      present for an asynchronous engine
- [ ] build under `-Wall -Wextra` (`tests/architecture.sh`), host fixture
      if supplied
- [ ] run the ladder in an emulator where one exists; on hardware where
      it is here (A2000 GBAPII++, A4000 ZZ9000)
- [ ] `Makefile`, `mkpkg.sh`, `prismsetup.c`, `prismprobe.c`, the
      installer's card list, README and `docs/cards.md` tables, `dist/ReadMe`, this document's
      "two kinds" if it is a new kind
- [ ] version string in the driver's `$VER` is the release's
- [ ] Credits in README, `docs/credits.md`, ReadMe, release notes; author kept on the commit
- [ ] "emulation only" or "tested on <hardware> by <name>" in the table

## 13. Where the rest is

* [driver-architecture.md](driver-architecture.md): how PrismD uses all
  this from the inside - surfaces, VRAM paging, shadows, the software
  pointer, the compositor.
* [driver-modules.md](driver-modules.md): the module protocol, handshake
  and lifetime in detail.
* [p96-drivers.md](p96-drivers.md), [uaegfx.md](uaegfx.md): the adapters; [install-named-monitors.md](install-named-monitors.md): what the installer changes on Caffeine OS-style startups.
* [zz9000-hw.md](zz9000-hw.md), [cirrus-picasso2-hw.md](cirrus-picasso2-hw.md):
  what two real boards taught us; the shape a `<board>-hw.md` takes.
