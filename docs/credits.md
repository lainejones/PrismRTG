# Credits

PrismRTG is written by Laine Jones, with Claude (Anthropic) as co-author -
noted in every commit. With thanks to:

* **Stefan Reinauer** - the build fixes (#3), the P96 card-driver adapter
  (#4), the native UAE RTG driver (#5), the format-aware surface operations
  (#6), the loadable board-driver modules (#8), the P96 memory pools,
  shadow transfers and UAE planar probe (#9) and the software pointer,
  screen dragging and PIP composition (#10).
* **Jusii** - the Z3660 driver: the board, its monitor switch, and fills,
  copies, text, lines and planar blits on its blitter (#13, #16-#20),
  written and tested on his own Z3660; the seven larger sizes (#14) and the
  Workbench staying on the card after a ScreenMode change (#15); and the
  S3 ViRGE/DX on a real card: its blanking, all 4 MB and its memory clock
  (#53, #58); and the Z3660 pointer that stayed missing after a screen
  without one (#92).
* **Dimitris Panokostas** (midwan, author of Amiberry) - reviewed the UAE
  driver and found its `SetPanning` / `BitMapExtra` bug (#5), and made
  Amiberry's RTG hardware pointer the default (8.4.0) so PrismRTG shows a
  pointer there ([amiberry#2388](https://github.com/BlitterStudio/amiberry/pull/2388)),
  and fixed the 32-bit write-back ([amiberry#2392](https://github.com/BlitterStudio/amiberry/issues/2392));
  for the ZZ9000, all of the card's memory on firmware 2.9.0+ (#54), custom
  sizes and refresh rates through the firmware's modelines (#55) and
  `GAMMA=` at every depth (#56).
* **polluks** and **yelworC** - the first test on a MiSTer FPGA (#2); **halle-saale** - passing on yelworC's PrismCheck report from it.
* **HANSolo-0007** - the first real card through the P96 adapter, an Apollo
  Vampire, with PrismCheck reports and the findings behind beta 5's
  Workbench drag images, planar-blit check, 16:9 sizes and PrismPrefs
  switches (#1).
* **fboldog** - selected icons without an image of their own: the "invert
  through mask" minterm, and blits that change only the source's planes,
  with the `icondraw` and `pencheck` tools to compare them with a native
  screen (#24) - found while adding Picasso II emulation to his
  [rp2350-amiga](https://github.com/fboldog/rp2350-amiga); and boards that
  need a shadow copy of the screen: no shadow for a card that only has a
  software pointer, faster shadow uploads, the shadow kept in fast RAM, and
  a Workbench mode that fits a machine with little of it, with the test
  cards to check them (#29, #30), plus a fix to `tmpltest`'s reference
  checks (#28).
* **kadibamler** - found FS-UAE's 640x480 limit (#21) and the Workbench 3.2
  freeze on an icon dropped on the title bar (#22).
* **solskogen** - the MINIMIG driver for the MiSTer Minimig-AGA core's RTG,
  written and tested on a real MiSTer (#32), the boot failsafe report behind
  1.4's quick-reboot fix, the newer-NDK build fix (#26), the faster
  CyberGraphX pixel-array calls with the `cgxbench` tool (#35), the build
  with make (#36), the UAE RTG pointer-size and planar-pen fixes (#40), and
  the Minimig driver's use of the core's RTG blitter (#52).
* **codewiz** - found and fixed the low-memory read in the `FreeBitMap()` and `GetBitMapAttr()`
  patches on a NULL bitmap that MuForce reported (#33, #34); wrote the
  [p96cts](https://github.com/codewiz/p96cts) conformance suite and ran it
  against PrismRTG (#37), with the fixes for COMPLEMENT lines and fills
  (#38, #39), the plane mask and inverted destination in true colour
  (#41, #42) and `BitMapScale()`'s sampling (#43); found the missing
  `ScrollRaster()` damage in simple-refresh windows (#44), the backfill hook
  `ScrollRasterBF()` left out (#46) and the missing pointer on Amiberry's
  ZZ9000 (#45); fixed PrismBench with a big system font (#48, #50); and
  measured PrismRTG against P96, which led to the faster layer locks,
  `AreaEnd()` and masked blits (#49); and made the boot flag file movable or
  off with `BOOTFLAG=` (#51); fixed text on Amiberry's S3 Trio64 and took the
  measurements behind the Trio64's text and lines on its drawing engine (#59);
  wrote the Trio64's hardware pointer (#60); and made the drawing engine work
  on a real CyberVision 64 (#72, #73) and found its missing 1280x768 (#75);
  and measured where the CyberVision 64 and the p96 pixel calls were behind
  P96 (#74, #76).
* **flype44** - a Workbench larger than its mode (#77), SGrab on deep screens
  (#78), pen 0 around `DisplayBeep()` (#79), Low Res pointers and pointer hot
  spots (#80), `WaitBOVP()` for drivers that can wait (#82), monitor sleep for
  programs (#83), dragged screens and their videos shown by the board (#84,
  #86), the mouse limits of screens of different sizes (#85), drags of more
  than 16 files and drags without flicker (#87), one chip RAM plane for all
  bitmaps (#88), and short sideways copies in VRAM (#89).
* **LIV2** - found and fixed Viaduct's PC screen: a bitmap shallower than its
  PrismRTG friend is planar (#61); reported the Picasso II pointer colours, the
  software pointer flicker, and the software pointer that vanished while the
  screen was drawing.
* **Individual Computers**, **Alexander Kneer**, **Tobias Abt** and **Thomas
  Richter** - the P96 driver development headers in `src/p96sdk` (CC-BY),
  which the P96 card-driver adapter is built with.
* **Toni Wilen** - WinUAE, in which every Cirrus board here was tested,
  and whose source is the only public description of the Graffity and of the
  Picasso IV's board logic.

## Where the hardware knowledge came from

PrismRTG's drivers are its own code, written from hardware facts: register
numbers, bit meanings and command sequences. No board's data book was
available, so those facts were read from these public sources (licences in
brackets; the exact files and revisions are listed in
[docs/cirrus-picasso2-hw.md](cirrus-picasso2-hw.md) §10 and
[docs/zz9000-hw.md](zz9000-hw.md)):

* **MNT Research / Lukas F. Hartmann** - the ZZ9000 card driver and
  firmware (GPL-3.0-or-later), for the ZZ9000's registers and mailbox.
* **NetBSD** `grf_cl` (BSD), **Linux** `cirrusfb` (GPL-2.0),
  **xf86-video-cirrus** (MIT), **QEMU** `cirrus_vga` (MIT), **86Box** and
  **PCem** via WinUAE (GPL-2.0) - the Cirrus GD542x/543x registers and
  blitter.
* **Matthias Heinrichs** - the GBAPII++ / A500-GraKa design files, for
  that board's bus and monitor switch.
* **Individual Computers** - the P96 driver development headers (above),
  which also define the Picasso96 API numbers PrismRTG's own
  `Picasso96API.library` implements.
* **flype and the APOLLO-Team** - the SAGA.card source in
  [flype44/Vampire](https://github.com/flype44/Vampire) (MPL-2.0), and
  **Jason S. McMullan** - [ezrec/saga-drivers](https://github.com/ezrec/saga-drivers)
  (MIT): the Vampire V4's SAGA video registers, for the SAGA test driver
  ([docs/saga-hw.md](saga-hw.md)).
* **The Minimig-AGA MiSTer core's authors** -
  [MiSTer-devel/Minimig-AGA_MiSTer](https://github.com/MiSTer-devel/Minimig-AGA_MiSTer)
  (GPL; the scaler `ascal.vhd` by TEMLIB), and **Alastair M. Robinson**
  with the FPGAArcade Replay.card contributors (Jakub Bednarski, Mike
  Johnson, Jim Drew, Erik Hemming, Nicolas Hamel) for its MiSTer.card
  (LGPL-2.1): the core's RTG registers and pixel formats, for the MINIMIG
  driver ([docs/minimig-hw.md](minimig-hw.md)).
* **PCem** via WinUAE (GPL-2.0), **mheyer32** -
  [p96drivers](https://github.com/mheyer32/p96drivers), and **Thomas
  Richter** - openpci.library and its documentation: the S3 Trio64's
  registers and how a PCI card is found behind an Amiga PCI bridge, and
  **The XFree86 Project and the X.org s3virge driver's authors** -
  [xf86-video-s3virge](https://gitlab.freedesktop.org/xorg/driver/xf86-video-s3virge)
  (MIT): the S3 ViRGE's set-up, streams processor and drawing engine, for
  the S3TRIO driver ([docs/s3-trio64-hw.md](s3-trio64-hw.md)).

Programs talk to PrismRTG through the cybergraphics and Picasso96
interfaces: their function and tag numbers are reproduced so that existing
programs work; the implementations behind them are PrismRTG's own.

Contributions are welcome; everyone whose code or findings go into PrismRTG
is named here and in the release notes.

Back to the [README](../README.md).
