# PrismRTG

Graphics card (RTG) software for AmigaOS 3.x. PrismRTG puts Workbench and
programs on a graphics card in 256 colours, 16-bit and 24/32-bit, drawn by the
card's blitter, with a hardware mouse pointer. Its own `cybergraphics.library`
and `Picasso96API.library` are built in, for programs that ask for one.

It takes the place of Picasso96 on the Amiga it runs on, and needs neither
Picasso96 nor CyberGraphX installed. It was written so that its author has an
RTG system he can maintain himself: when something is wrong it can be fixed the
same day. It is free software under the GPL.

![PrismPrefs on a PrismRTG Workbench (WinUAE, emulated Picasso II+, 800x600 16-bit)](docs/prismprefs.png)

**[Download](https://github.com/lainejones/PrismRTG/releases)** ·
[Install](#install) · [Cards](docs/cards.md) · [Features](docs/features.md) ·
[Settings](docs/prismprefs.md) · [Known limits](docs/known-limits.md) · [Report a problem](#reporting-a-problem)

## What you need

* Kickstart 3.1 or newer (the Workbench disks may be 3.0)
* a 68020 or better; no FPU needed
* fast RAM recommended: 4 MB runs Workbench and many programs
  ([what fits in how much](docs/memory.md))
* one of the cards below

## Supported cards

| Card | Tested on |
|---|---|
| MNT ZZ9000, Zorro III | Real card |
| GBAPII++ | Real card |
| Z3660 accelerator, RTG output | Real card |
| MiSTer, Minimig-AGA core | Real MiSTer |
| MiniKick (not released yet) on a G4 Mac mini, with the driver that comes with it | Real Mac mini |
| Apollo Vampire (SAGA), through its P96 driver | Real Vampire, by a user |
| S3 ViRGE/DX on a PCI bridge (from 1.5 beta 1) | Real card |
| S3 Trio64 and ViRGE on a PCI bridge (from 1.5 beta 1) | Emulator only |
| Phase 5 CyberVision 64 (from 1.5 beta 11) | Real card, by a user |
| Village Tronic Picasso II, II+ and IV | Emulator only |
| Piccolo, Piccolo SD64, GVP Spectrum 28/24, Ateo Graffity | Emulator only |
| UAE's own RTG card (WinUAE, Amiberry, FS-UAE) | Emulator |
| MNT ZZ9000, Zorro II | Not tested |

[docs/cards.md](docs/cards.md) has the sizes and depths of each card, the
firmware it needs, the emulators, and how to use an existing P96 card driver.
If you have one of the "emulator only" cards, a report from the real thing is
very welcome.

## Install

1. Unpack the archive, open the `PrismRTG` drawer and double-click
   **Install_PrismRTG**.
2. It finds the card. If Picasso96 is installed it asks whether to back it up;
   nothing of Picasso96 is ever deleted.
3. Choose the screen Workbench should open on, then reboot.

![The installer's Picasso96 question](docs/installer-picasso96.png)

PrismRTG and Picasso96 cannot both be active on one Amiga. To update or remove
PrismRTG, run the installer again.

**If the screen stays dark:** hold the left mouse button during boot and
PrismRTG does not start. Then use `Prefs/PrismPrefs` to switch the mode off,
change its refresh rate or turn the blitter off.

More in [docs/install.md](docs/install.md): updating and removing, which files
go where, and translations.

## Features

* Workbench and programs at 8, 15, 16, 24 and 32 bits, as far as the card goes
* CyberGraphX and Picasso96 programs run without either installed
* [PrismPrefs](docs/prismprefs.md) to choose modes and refresh rates, with a
  Test button; every option explained, tab by tab
* [Two cards at once](docs/features.md#two-boards-at-once), each with its own monitor
* [Your own screen sizes](docs/features.md#your-own-sizes) and refresh rates
* [Screen mode promotion](docs/features.md#screen-mode-promotion): PAL and NTSC
  screens open on the card
* [Chipset screens copied to the card](docs/features.md#chipset-screens-on-the-board),
  for a setup with one monitor
* [Video layers](docs/features.md#video-layers) for video players
* [Boot failsafe](docs/features.md#boot-failsafe): a start that hangs is skipped
  at the next boot
* [Gamma](docs/features.md#gamma), [monitor sleep](docs/features.md#monitor-power-saving),
  an [ARexx port](docs/features.md#arexx-port) and an
  [update check](docs/features.md#update-check)

[docs/features.md](docs/features.md) explains each one and its settings, and
[docs/software.md](docs/software.md) lists programs seen running.

**Speed:** measured in October 2026 with the included `PrismBench`, 8-bit
drawing was level with Picasso96 or faster in every test, on a ZZ9000 and on a
GBAPII++. In 24-bit on the GBAPII++, Picasso96 was faster in several.
[docs/speed.md](docs/speed.md) has the tables.

## Good to know

* It is early software, tested daily on two machines: an A4000 with a ZZ9000 and
  an A2000 with a GBAPII++.
* A card that has only run in an emulator may behave differently for real.
* PrismRTG cannot tell which sizes your monitor takes, so use the Test button.

The full list is in [docs/known-limits.md](docs/known-limits.md).

## Reporting a problem

Download **PrismCheck** from the [release page](https://github.com/lainejones/PrismRTG/releases)
and double-click it with PrismRTG running. In 2 to 5 minutes it records the
system, the card and PrismRTG's settings, runs the drawing and Picasso96 tests,
and puts it all in one text file. Attach that file to an
[issue](https://github.com/lainejones/PrismRTG/issues) with a few words on what
you saw.

**A card PrismRTG doesn't find?** Double-click **PrismProbe** in the PrismRTG
drawer. It only reads, so it is safe with Picasso96 running. Attach
`RAM:PrismRTG-report.txt` to a
[card report](https://github.com/lainejones/PrismRTG/issues/new?template=card-report.yml).

## Building and contributing

`make` builds it with amiga-gcc under WSL or Linux:
[docs/building.md](docs/building.md). To add a card, start with
[docs/writing-a-driver.md](docs/writing-a-driver.md);
[docs/architecture.md](docs/architecture.md) is the technical overview.
Contributions are welcome: [CONTRIBUTING.md](CONTRIBUTING.md).

## Credits

PrismRTG is written by Laine Jones, with Claude (Anthropic) as co-author. With
thanks to **Stefan Reinauer**, **Jusii**, **Dimitris Panokostas** (midwan),
**solskogen**, **fboldog**, **codewiz**, **LIV2**, **HANSolo-0007**,
**kadibamler**, **polluks**, **yelworC**, **halle-saale**, **Toni Wilen**,
**Individual Computers**, **Alexander Kneer**, **Tobias Abt** and
**Thomas Richter**.

[docs/credits.md](docs/credits.md) says who did what, and names the sources the
hardware knowledge came from.

## Licence

GNU General Public License, version 3 (GPL-3.0-only). Copyright (c) 2026 Laine
Jones and Stefan Reinauer; each source file names its authors. See
[LICENSE](LICENSE).
