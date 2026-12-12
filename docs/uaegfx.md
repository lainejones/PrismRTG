# Native UAE RTG candidate

The native backend is packaged as `LIBS:Prism/UAEGFX.driver`.

Since 1.2 beta 2 nothing has to be set by hand. The installer recognises
UAE's RTG card (it reports "UAE RTG card"; `PrismSetup DETECT` returns
card 11), and `BOARD=AUTO` falls back to this driver when none of
Prism's own boards is found and the emulator's `uaegfx.card` is in the
library list. The installer suggests a 16-bit Workbench on it. To select
it explicitly anyway:

```text
Run >RAM:PrismD.log PrismD BOARD=UAEGFX
```

For boot-time use, set `BOARD=UAEGFX` in both `ENV:Prism.prefs` and
`ENVARC:Prism.prefs`. PrismPrefs calls this option "UAE (native)".

Caffeine OS in WinUAE was the test system for this: see
[installing on systems that name their monitors](install-named-monitors.md)
for what the installer changes there.

Enable UAE RTG memory. The emulator's hardware cursor is optional. Keep P96's
monitor programs disabled, just as for other Prism drivers. Neither
`P96CARD` nor `P96MONITOR` is used by this driver.

## Interface

`src/drv_uaegfx.c` implements the Prism board interface independently of
`drv_p96.c`. Modern UAE publishes its RTG host traps through an
emulator-resident library named `uaegfx.card`. The driver opens that
already-resident interface, initializes its host context, and calls the
returned ROM entry points. It never loads a `.card` file from disk and
needs neither P96's core nor an installed P96 driver package.

This is not a new register-level interface to UAE: the emulator's wire
protocol uses P96-shaped BoardInfo, ModeInfo and RenderInfo records. The
shared SDK headers supply those binary layouts. The old numbered uaelib
RTG hooks are not used; modern UAE rejects them when its resident card
interface is installed.

Prism builds its own virtual modes at nominal 60 Hz within the emulator's
reported dimensions and available memory. It uses tightly packed bitmap
rows (and wider virtual rows via `pitchPixels` for oversized autoscroll and
span screens) and one enabled format per depth slot (8, 15, 16, 24 and 32
bits). It does not import P96 mode files or use the generic adapter's mode
selection. Host refresh and presentation remain emulator settings.

Palette changes, display switching, panning, fills, overlapping copies,
colour-expanded text (8, 15, 16, 24 and 32 bits) and hardware sprites use
UAE host operations. Fill, copy, template and minterm blits all install CPU
fallbacks if UAE declines an operation. Plain planar copies use the host
hook when a startup probe (#9) confirms its output in each direct-colour format;
missing or broken hooks use a CPU fallback. Other drawing uses Prism's core.
Host blits complete synchronously. Vblank waits use graphics.library's
WaitTOF; UAE's card WaitVerticalSync entry point is a no-op.

UAE RTG memory is linear, so bitmaps use direct VRAM pointers; this driver
does not use shadow mode. The hardware cursor takes pointers up to 32x64
pixels and is used when WinUAE or Amiberry provides one; a wider pointer is
drawn by the software pointer. Without it, for example
with WinUAE's hardware sprite turned off or in the libretro build, Prism
draws its software pointer into the shown bitmap. When UAE advertises
`BIF_VGASCREENSPLIT`, vertical RTG screen dragging (`DRAGGING=ON`) uses
`SetSplitPosition` directly without software composition (falling back to
the compositor for mixed formats or overlaid PIPs). When UAE advertises
`BIF_VIDEOWINDOW`, `PF_YUV_CGX` (`RGBFB_Y4U2V2`) video overlays use UAE's
`SFT_MEMORYWINDOW` feature directly; other PIP formats and edge-clipped
overlays stay on Prism's compositor. There is no multi-board support, and
compatibility with every UAE fork or version is not implied. See
[driver architecture](driver-architecture.md) for the pointer, composition
costs and PIP limits.

## Lifetime

UAE retains the host context and installs interrupt servers during card
initialization. Ctrl-C removes Prism's display patches after its screens
and API users close, disables the card interrupt, and switches to native
Amiga video. The driver module and its context then remain resident until reboot;
PrismD itself exits. The final diagnostic is flushed before PrismD closes
its output.
The generic adapter and native driver share a claim guard; reboot before
changing between them or restarting either one.

## Development

The host-side reference implementations are WinUAE's
[Unix RTG backend](https://github.com/tonioni/WinUAE/blob/master/od-unix/rtg.cpp)
and [Windows RTG backend](https://github.com/tonioni/WinUAE/blob/master/od-win32/picasso96_win.cpp).

`tests/uaegfx_guest.c` exercises the native driver in a dedicated UAE boot,
including all four byte depths, mode bounds, host fills and copies,
fallback rendering, palette and sprite calls. It reports through the
Amiga serial port and retains the context until reset. `sh tests/architecture.sh`
builds it (amiga-gcc, `-O2 -m68020-60 -noixemul -Isrc -Isrc/p96sdk`,
linked with `src/boardops.c` and `src/rtg_ops.c`).
