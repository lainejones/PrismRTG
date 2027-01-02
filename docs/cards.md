# Supported cards

Every card PrismRTG drives, what it was tested on and what it can do.

| Card | Chip | Tested on | Status |
|---|---|---|---|
| MNT ZZ9000, Zorro III | firmware 2.9.1 | A4000, 68060 | Real hardware. Blitter fills, copies, text, lines; hardware pointer. 8/16/32-bit, tested up to 1280x1024 (1920x1080 is offered too, and up to 2560x1440 with the larger sizes switched on). Monitor sleep from firmware 2.7, video overlay from 2.8. Your own sizes and refresh rates (custom modelines) need BlitterStudio firmware 2.8.0 or later. Also runs on the XACP-ZZ9000 firmware (1.19 and later), without those extras. |
| GBAPII++ (Picasso II remake) | Cirrus GD5434, 2 MB | A2000, 68030 | Real hardware. Blitter fills, copies, text (8/16/32-bit); hardware pointer. 8/16-bit up to 1024x768, 24-bit 640x480, 32-bit 800x600. |
| Z3660 accelerator (A4000), RTG output | firmware 1.03+, `autoconfig_rtg YES` | A4000, 68060 | Real hardware. 8/15/16-bit in the firmware's fixed modes, 32-bit up to a 108 MHz pixel clock (1280x1024, 1600x900), 320x200/240 doubled; hardware pointer, the monitor switch (`monitor_switch` in z3660cfg.txt, or `ENV:Z3660-MONSWITCH`). Blitter fills, copies, text, lines, planar blits. |
| Village Tronic Picasso II / II+ | Cirrus GD5426/28 | WinUAE only | Emulation only: never run on a real card. 8/16-bit, 24-bit 640x480. |
| Ateo Concepts Graffity (Zorro II and III) | Cirrus GD5428 | WinUAE only | Emulation only, from WinUAE's description of the board. Same as the Picasso II+. |
| Piccolo SD64, Zorro II | Cirrus GD5434 | WinUAE only | Emulation only. 8/16/24/32-bit, blitter as on the GBAPII++. |
| Piccolo, Zorro II | Cirrus GD5426 | WinUAE only | Emulation only. 8/16-bit, 24-bit 640x480. |
| GVP Spectrum 28/24, Zorro II | Cirrus GD5428 | WinUAE only | Emulation only. 8/16-bit, 24-bit 640x480. |
| Village Tronic Picasso IV, Zorro II and III | Cirrus GD5446, 4 MB (2 MB used) | WinUAE only | Emulation only, with WinUAE's model of the card (it needs the card's flash ROM). Native driver from 1.1 beta 8: blitter fills, copies, text (8/16/32-bit); hardware pointer; 8/16-bit up to 1280x720, 24-bit 640x480, 32-bit 800x600. |
| S3 Trio64 and S3 ViRGE (ViRGE/DX, /GX), PCI, behind an Amiga PCI bridge that openpci.library knows | S3 86C764, 86C325, 86C375 | ViRGE/DX: A4000, 68060 (Firebird); the others WinUAE only | From 1.5 beta 1. Real hardware for the ViRGE/DX (a Diamond Stealth 3D 2000 Pro, 4 MB): tested at 8-bit up to 1024x768, 16-bit up to 1280x720 and 32-bit up to 800x600. The Trio64 and the plain ViRGE have run on WinUAE's emulated Prometheus only, the ViRGE/GX nowhere yet. With 4 MB: 8/15/16-bit up to 1280x720, 32-bit up to 960x540; fills and copies on the card's drawing engine, and on the Trio64 text and lines too. Set `BOARD=S3TRIO` in `ENVARC:Prism.prefs` to try it, and please report how it goes ([docs/s3-trio64-hw.md](s3-trio64-hw.md)). |
| Phase 5 CyberVision 64, Zorro III | S3 86C764 (Trio64) | A4000, 68040; Amiberry and WinUAE | Real hardware with the driver from #73 (before it, the blitter drew garbage on the real card, #72): p96cts passes at 800x600 at 8 and 16 bits, PrismBench at 640x480x8; 32-bit not tested on the real card yet. Uses the `S3TRIO` driver and is detected automatically. 8/15/16-bit up to 1280x720 (1280x768 as a custom size), 32-bit up to 960x600. Blitter fills, copies, text and lines, and raster operations (from 1.5 beta 12, emulator only so far); hardware pointer (from 1.5 beta 10); monitor switch. See [docs/s3-trio64-hw.md](s3-trio64-hw.md), section 10. |
| MiSTer Minimig-AGA core, RTG frame buffer (Zorro III board, or fixed addresses on older cores) | CPU set to 68020 or 68030 (with the 68EC020 the core has no RTG); releases before November 2026 too (fixed addresses) | none | Real hardware: fixed addresses on the AP060 fork's 68060 (PrismBench exact at 8/16/24/32-bit), and the Zorro III board with its blitter on Minimig-AGA. The installer finds it and Auto selects it (`BOARD=MINIMIG` forces it). 8/15/16/24/32-bit up to 2048x2048 in 8 MB; the output timing comes from MiSTer.ini, so no refresh rates. Cores from December 2026 on (MiSTer-devel/Minimig-AGA_MiSTer#307) add a coherent fill/copy/line/template/planar blitter; older cores stay on the CPU. No hardware pointer; 15-bit is derived from the scaler source only. |
| MiniKick's graphics card (a PowerPC G4 Mac mini running as an Amiga, picture on its Radeon) | MiniKick's own Zorro III board, 16 MB | G4 Mac mini; QEMU | Real hardware. The driver, `MINIKICK.driver`, comes with MiniKick (not released yet) and not with PrismRTG: it goes in `LIBS:Prism`. 8/16/32-bit up to 1920x1200, as far as the monitor goes; tried on the real Mini at 1024x768 and 1280x1024. Fills, copies, text, lines and planar blits run as PowerPC code; hardware pointer. |
| MNT ZZ9000, Zorro II mode | | none | Untested. No blitter or pointer support in this mode. |
| Apollo Vampire (SAGA), through its P96 driver | `vampiregfx.card` 1.61 | Vampire, reported by a user (#1) | Real hardware, not tested here. 1.1 beta 3 with `BOARD=P96`: every drawing test passes at 8, 16, 24 and 32 bits, `p96test` 0 of 29 failed, screens up to 1280x720 24-bit. One failure, planar blits at 16 bits, is handled from beta 5 (the card's own planar blit is checked first and replaced if wrong). |

Needs Kickstart 3.1 or newer (the Workbench disks may be 3.0) and a 68020 or
better. No FPU needed. On Kickstart 3.0 PrismD does not start.

## Monitor detection

Neither of the two cards tested here (the ZZ9000 and the GBAPII++) lets software read what the monitor supports (the ZZ9000
firmware has no DDC code; the GBAPII++ does not wire the chip's DDC data
pin), so there is no automatic monitor detection: use the Test button.

## Loadable board drivers

PrismD loads the selected backend from `LIBS:Prism/<name>.driver`, with
`PROGDIR:Drivers` as a fallback for running a build in place. The installer
copies the supplied PICASSO2, ZZ9000, Z3660, P96, UAEGFX, SAGA and MINIMIG
modules. From 1.1 beta 8 the driver interface is frozen: a module built for one release keeps
loading in every later one, and only a module newer than PrismD is refused
("doesn't fit this PrismD"). Earlier modules (protocol 3) need rebuilding once.

A driver for another board is one C file built with
`sh tools/mkdriver.sh NAME src/drv_name.c`; `BOARD=NAME` selects it, and
with the board on Auto PrismD tries every other `.driver` in `LIBS:Prism`
after its own. The installer looks there too: with none of the supplied
cards in the machine but another card's `.driver` in `LIBS:Prism`, it names
that driver and goes on instead of asking whether to install without a
card. The minimal driver is a mode set and a display start;
`src/drv_template.c` is the starting point,
[docs/writing-a-driver.md](writing-a-driver.md) the guide, with
`PrismTest` to check a driver before PrismD runs on it, and
[docs/driver-development.md](driver-development.md) the full
contract and how to submit a finished driver.

Each loaded module uses its own 16 KB process stack and keeps its callbacks
alive until PrismD stops. The memory measurements above describe the
previous linked build. P96/UAE contexts still stay resident when their card
requires it, while PrismD itself can exit. See
[the module interface and lifetime](driver-modules.md).

## Existing P96 card drivers

The experimental `BOARD=P96` backend loads a P96 `.card` driver directly,
without loading P96's `rtg.library` or monitor program. For example, UAE's
resident driver can be selected with:

```text
Run >RAM:PrismD.log PrismD BOARD=P96 P96CARD=uaegfx.card
```

For boot-time use, set `BOARD=P96` and `P96CARD=uaegfx.card` in
`ENVARC:Prism.prefs` and `ENV:Prism.prefs`. Physical-card drivers normally
use a path such as `LIBS:Picasso96/CyberVision64.card`. Leave any required
chip driver installed as well. The existing P96 monitor programs must
remain disabled, as with native Prism drivers.

Since 1.2 beta 2 the installer sets this up itself when a Picasso96
monitor names a card driver that is in `LIBS:Picasso96` and Prism has no
native driver for the card, and `BOARD=AUTO` tries the adapter last.

See [P96 driver configuration and limits](p96-drivers.md) before
using this backend. It supports linear framebuffers, not every P96 memory
model, and a claimed driver remains resident until reboot. This provides
uaegfx through its P96 driver. A separate native candidate is available below.
Tested here with UAE's `uaegfx.card` in WinUAE 6.0.3 at 8, 16 and 32 bits
(every PrismRTG test and `p96test`). The first physical card reported is
the Apollo Vampire with `vampiregfx.card` (see the card table).

## Native UAE RTG candidate

`BOARD=UAEGFX` selects the native candidate, which binds UAE's resident
RTG host interface directly without loading a `.card` file or using the
P96 adapter:

```text
Run >RAM:PrismD.log PrismD BOARD=UAEGFX
```

Enable UAE RTG memory; PrismRTG uses its hardware cursor when it is on and draws its own pointer when it is off. Since 1.2 beta 2 the installer
recognises UAE's RTG card and `BOARD=AUTO` falls back to this driver when
none of Prism's own boards is there; see [native UAE configuration and
limits](uaegfx.md). For Caffeine OS and other systems whose
Startup-Sequence loads only the monitors it names, see
[installing on systems that name their monitors](install-named-monitors.md).
Tested in WinUAE 6.0.3 at 8, 16 and 32 bits (every PrismRTG test and
`p96test`).

## In emulators

| Emulator, card | Board in PrismPrefs | Status |
|---|---|---|
| WinUAE, Picasso II / II+, Piccolo, Piccolo SD64, Spectrum, Graffity, Picasso IV (Zorro II and III where the card has both) | Auto | Tested: every PrismRTG test passes on each; the figures per board are in [docs/emulated-cards.md](emulated-cards.md) |
| WinUAE 6.0.3, UAE RTG Zorro III or Zorro II | UAE (native), or P96 driver with `P96CARD=uaegfx.card` | Tested at 8, 16 and 32 bits: every test passes |
| Amiberry 8.4.0 (Linux), UAE RTG | UAE (native) | Tested at 8, 16 and 32 bits: every test passes, with `rtg_nocustom=false` too. (8.3.0 lost some of what was drawn on 32-bit screens with `rtg_nocustom=false` and ZeroCopy on, [amiberry#2392](https://github.com/BlitterStudio/amiberry/issues/2392); fixed in 8.4.0) |
| Amiberry 8.4.0 (Linux), ZZ9000 (Zorro III) | Auto | Tested: Workbench and every PrismRTG test pass, from beta 6 on (earlier PrismD builds switched the display on and off inside one frame at start-up, which 8.4.0 does not survive) |
| Amiberry inside RetroArch (libretro) | UAE (native) | Not tested. The libretro build has no RTG hardware pointer, so PrismRTG draws its software pointer (tested with WinUAE's hardware sprite turned off) |
| FS-UAE 3.1.66 (Linux), UAE RTG | UAE (native), or P96 driver with `P96CARD=uaegfx.card` | Tested at 8, 16 and 32 bits: every test passes, both ways. FS-UAE 3.1 cannot open files that are read-only on the host, so a system folder shared from Windows with read-only files will not boot until the attribute is cleared |
| MiSTer (FPGA), ZZ9000 core | Auto (ZZ9000) | Reported working with beta 3 (issue #2). No pointer appears by itself: tick "Soft pointer" in PrismPrefs (`SOFTWAREPOINTER=ON`) and reboot (confirmed on a MiSTer). At 8 bits the core's text blit put glyphs a pixel or more to the left, probably the odd spacing seen in the Shell; from beta 5 on PrismRTG checks each board's text blit at start-up and draws text on the CPU where it comes out wrong (not yet run on a MiSTer). At 16 bits most drawing checks failed in that beta 3 report; no later report yet |

On UAE's RTG card PrismRTG uses the emulator's hardware pointer ("Hardware
sprite emulation" in the RTG settings) when it has one: WinUAE has it on by
default, and so has Amiberry from 8.4.0 on (8.3.0 has it off). Without it,
PrismRTG draws its software pointer instead.

Back to the [README](../README.md).
