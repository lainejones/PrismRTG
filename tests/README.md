# PrismRTG tests

## Running

Inside WSL, from the repository root:

    make check                    # architecture.sh, catalog.sh and guide.sh
    sh tests/architecture.sh      # whole host suite (runs p96-adapter.sh too)
    sh tests/p96-adapter.sh       # the P96 adapter fixture on its own

Needs only amiga-gcc (`/opt/amiga/bin`, added to `PATH` by the scripts) and
vamos from amitools (`vamos` on `PATH`, else `~/amitools-venv/bin/vamos`;
override with `VAMOS=...`, the compiler with `CC=...`). Each fixture is
built as a 68020 AmigaOS program and run under vamos (`-C 68020`); a failed
`assert` aborts the program and the script stops with a non-zero exit.
Binaries go to `out/tests/`. The suite ends with `All host tests passed.`

Fixtures `#include` the driver/source file they test and stub the rest of
PrismD. They define the library bases they mention (`GfxBase = NULL`, ...)
so libnix does not auto-open graphics.library or expansion.library, which
vamos does not provide. When a `src/` change adds a new external call to
one of these files, the test needs a matching stub.

## Host fixtures (run under vamos)

| Fixture | Checks |
|---|---|
| `boardops.c` | `board_fill/copy/line/ellipse/pattern/blend` contracts: bounds and format rejection, retry vs. failure, `PBF_ACCEL_BROKEN` after a fault |
| `cirrus_limits.c` | Picasso II/GD542x/5434 blitter surface limits and the blit-timeout path (`drv_picasso2.c`) |
| `z3660_modes.c` | Z3660 modes: every PrismPrefs size at 8/15/16/32-bit maps to a firmware mode, the 320-wide ones doubled, refresh-specific ids, refusals (`drv_z3660.c`) |
| `z3660_switch.c` | Z3660 monitor switch: `monitor_switch` line and level bits to CIA-B port A and DDRA, other port bits kept (`drv_z3660.c`) |
| `z3660_blit.c` | Z3660 mailbox fills, copies, text, lines and planar blits: the 565 command and colour placement for 15/16-bit, 8/32-bit colours, same-surface byte copies vs. between-surface copies from 32-bit words, declines (`drv_z3660.c`) |
| `z3660_sprite.c` | Z3660 hardware pointer against the firmware's vertical blank order: hide and show in one frame, moves while hidden, an image loaded while hidden (`drv_z3660.c`) |
| `minimig_modes.c` | MiSTer Minimig RTG: legacy core blitter operations decline without VRAM writes, FORMAT value per depth, 16-byte row stride, size and VRAM limits, refusals (refresh, autoscroll), display start address with the high word written only on change, CLUT, monitor switch and shutdown (`drv_minimig.c`) |
| `minimig_blit.c` | MiSTer Minimig versioned RTG blitter on a software model of `rtg_blit.v`: register values, random fills/copies at every depth, overlap order, lines, transparent text templates, planar conversion/palette byte order, declines, and a stuck blitter disabling acceleration (`drv_minimig.c`) |
| `zz_surfaces.c` | ZZ9000 mailbox commands: 15-bit fills/lines via the 565 colour mode, same-surface vs. between-surface byte copies, declines (`drv_zz9000.c`) |
| `zz9000_modes.c` | ZZ9000 mode selection: firmware presets with their refresh rates, custom modelines for other sizes and rates (GTF, CVT reduced blanking over 165 MHz), the PLL tuple against the firmware's own search, refusals, the staged commit (`drv_zz9000.c`) |
| `zz9000_xacp.c` | ZZ9000 probe by firmware version: BlitterStudio 2.x as before, XACP-ZZ9000 (1.19 and up) with the pre-2.9 layout and no overlay, DPMS or gamma, older 1.x and a dead bus refused (`drv_zz9000.c`) |
| `render_replay.c` | `render.c` fill/line/template/blit: CPU replay after a failed or retried hardware op, read-modify-write guards; copies to the side, near and far |
| `damage.c` | `changed_span` (shadow damage spans) |
| `row16.c` | `row16.h`: rows of RGB, RGBA, ARGB, grey and colour-table pixels to every 15/16-bit format, against `rgb16`, at odd and even addresses; every 15/16-bit pixel back to RGB, against `rgb32` |
| `div.c` | `div.h`: the divisions by a constant without a 64-bit product, against the plain ones |
| `shadow_upload.c` | `bitmap.c` shadow uploads racing a writer, partial-write failure, readback, eviction to fast RAM and back, low memory |
| `friend_bitmaps.c` | `bitmap.c` `AllocBitMap` with a Prism friend: shallower than the friend (Viaduct's 1-plane font) goes to graphics.library as a standard planar bitmap; the friend's depth, deeper, or `BMF_MINPLANES` is chunky in the friend's format; the chip plane all bitmaps share, larger when one needs it, freed with the last |
| `gels.c` | `gels.c`: up to 100 Bobs moved, on two screens at once, the background back under each at every `DrawGList` and `RemIBob`, the screen touched once a pass; without memory nothing stays behind |
| `pointer_mode.c` | `pointer.c`: hardware cursor used or dropped per mode |
| `swpointer_move.c` | `pointer.c`: the software pointer moving in the shown bitmap - never a picture without the whole pointer, background right after every move (overlapping, far, at an edge) |
| `presentation.c` | `present.c` + `pointer.c`: no composition for the pointer alone, PIP/dragging composition, shadow-mode in-place scanout, split screens, bands (screens behind pulled down, of another depth, paged out, refused, kept until a composed frame is ready), the cursor on a span screen, damage-only writes, allocation/upload failure keeps the hardware sprite, software sprite with save-under, CLUT remapping |
| `pip_overlay.c` | `p96.c`: the video layer a board shows, as the screens move: whole or not at all without `setBands`, cut to what is seen of its screen with it, on a screen behind, out of sight, beside a second layer |
| `driver_module.c` | Driver module request: ABI, size, board layout and ops ABI mismatches are rejected |
| `check060.sh` + `check060.py` | PrismD and the board drivers hold no instruction a 68060 only has through 68060.library (64-bit MULU.L and the like, which gcc makes of divisions by constants): PrismD can start before that library. Needs a finished build in `out/` |
| `stack_audit.sh` + `stack_audit.py` | PrismD's patches run on the calling program's stack: compiles PrismD and the drivers to assembly with `-fstack-usage`, follows every call (render callbacks charged to the function that hands them to `clip_rp`, register calls into the drivers' installed hooks), and fails if any patch's deepest chain plus the stub's frame exceeds 1,536 bytes (`STACK_BUDGET`). Extra edges the assembly cannot show go in `stack_indirect.txt` |
| `p96_adapter.c` (`p96-adapter.sh`) | `drv_p96.c` through the real 68k register ABI: fills, overlapping blits, templates, mode setup order, card memory pool and aperture, banked memory, planar probe, what selects shadow mode (a card's own allocator does, its soft sprite doesn't) |

## Guest exercisers (built, not run: reported as SKIP)

These need a real AmigaOS boot (WinUAE). `architecture.sh` builds them into
`out/tests/guest/` so they keep compiling. They report on the Amiga serial
port (`PASS` / `FAIL ...`) and claim the card until reset, so run each in a
dedicated boot with serial output captured, never on a working system.

| Program | Source / flags | What it does |
|---|---|---|
| `p96_guest` | `p96_guest.c` + `src/boardops.c src/rtg_ops.c` | Probes `uaegfx.card` through Prism's P96 adapter; fills, copies, templates and cursor at 8/16/24/32-bit |
| `uaegfx_guest` | `uaegfx_guest.c` + `src/boardops.c src/rtg_ops.c` | Same for the native UAE driver, plus mode limits, planar conversion through host and fallback callbacks |
| `driver_guest` | `driver_guest.c` (`-DDRIVER_ARGUMENTS='"BOARD=..."'`, default `BOARD=UAEGFX`) | Starts `C:PrismD`, runs `C:p96test DEPTH=8/16/24/32`, stops PrismD, checks its semaphore is gone. Needs the real modules in `LIBS:Prism/` |
| `driver_module_guest` | `driver_module_guest.c` | Boot task: runs `C:ModuleCheck >RAM:module.log` and checks the log for each expected message |
| `ModuleCheck` | `driver_module_guest.c -DMODULE_CHECK` + `src/driver_loader.c src/boardops.c` | Loads `MissingFixture` (absent), `OldFixture`, `FailedFixture`, `Fixture` (twice) and the fake `TEMPLATE` through `driver_open`; checks the template's name, VRAM size and the minimal callback set after `board_defaults` |
| `Drivers/TEMPLATE.driver` | `src/drv_template.c -DTEMPLATE_FAKE` via `tools/mkdriver.sh` | The new-driver template as a board that is 4 MB of fast RAM: the minimal contract (mode set + display start, the rest defaulted). PrismD runs on it in an emulator with `BOARD=TEMPLATE` |
| `shadow_guest` | `shadow_guest.c` | `shadow_guest CARD=LIBS:Picasso96/softsprite.card SHADOW=0` (or `ownfree.card SHADOW=1`): starts `C:PrismD BOARD=P96 P96CARD=<card>`, checks the board is in shadow mode or not, runs `C:p96test` and `C:tmpltest MODEID=$7A000301` (each must pass; their times are reported), stops PrismD. Needs UAE Zorro III RTG and a boot without PrismD |
| `softsprite.card`, `ownfree.card` | `shim_card.c -DSHIM_SOFTSPRITE` / `-DSHIM_OWNFREE` | Test P96 cards for `shadow_guest`: pass every call to UAE's resident `uaegfx.card`, then set `SoftSpriteFlags` (no shadow mode since 1.4b1) or install a `FreeCardMem` of their own that jumps on to the original (shadow mode). Copy them to `LIBS:Picasso96/` |
| `scroll_guest` | `scroll_guest.c` | ScrollRaster in a smart-refresh window another window partly covers (content crosses ClipRects and backing store); checks every pixel after the cover closes. Run on a Prism Workbench |
| `Drivers/Fixture.driver` | `module_fixture.c` | Module that answers READY, reports its stack size as `vramSize`, writes final output on STOP |
| `Drivers/FailedFixture.driver` | `module_fixture.c -DFIXTURE_NOT_FOUND` | Module whose probe fails (`PRD_NOT_FOUND`) |
| `Drivers/OldFixture.driver` | `module_fixture.c -DPRISM_DRIVER_ABI=2` | Module built for an older ABI (mismatch path) |

For the module test, copy `ModuleCheck` to `C:` and the three fixtures to
`C:Drivers/` (ModuleCheck looks in `PROGDIR:Drivers/`, then `LIBS:Prism/`),
and boot `driver_module_guest` as the startup program. It cannot run under
vamos: vamos has no `CreateNewProc`, so no driver process can be started.
