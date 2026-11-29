# S3 Trio64 on a PCI bridge: hardware notes

What the native `S3TRIO` driver (`src/drv_s3trio.c`) is written from.
Facts only; no code was taken over. The sources:

* **WinUAE** 6.0.2's S3 emulation (from PCem), `pcem/vid_s3.cpp`,
  `pcem/vid_svga.cpp`, `gfxboard.cpp`, `pci.cpp` (GPL-2.0). Line numbers
  below are this tree's. It is also the only "card" the driver has run on.
* **mheyer32/p96drivers**, commit `0e786af`, `s3trio64/` (no licence file:
  read for register numbers and values only). Its S3Trio64.card runs on
  real cards behind Amiga PCI bridges, so where it and the emulator
  disagree, both are written down.
* **openpci.library 40.16** (Thomas Richter, Aminet
  `driver/other/openpci68k.lha`): `Development/openpci.doc`, `openpci.fd`,
  `Include/libraries/pcitags.h`.

Status: **emulation only**. Everything marked "emulator" below has been
seen to work in WinUAE; nothing here has been tried on a real card.

## 1. Finding the card: openpci.library

* `FindBoardA(prev, tags)` (vector -204, A0/A1) walks the PCI devices
  matching `PRM_Vendor` (0x6EDA0000) and `PRM_Device` (0x6EDA0001);
  `GetBoardAttrsA(dev, tags)` (-210) fills the variables the tag values
  point to (openpci.doc "FindBoardA", "GetBoardAttrsA"; openpci.fd).
* The Trio64 is vendor **0x5333**, device **0x8811**
  (`vid_s3.cpp` 2721-2725; lspci on the box: "86C764/765 Trio 64/64V+").
  Revision bit 6 set means a Trio64V+ (`s3trio64_common.cpp` 24-25).
* `PRM_MemoryAddr0` (0x6EDA0010) is the 68k address of BAR 0, the linear
  frame buffer; `PRM_MemorySize0` (0x6EDA0020) its size. The emulated
  card asks for 8 MB (only bits 31-23 of the BAR are writable,
  `vid_s3.cpp` 2738-2741, 2770-2777).
* `PRM_LegacyIOSpace` (0x6EDA000E) is the 68k address of PCI I/O port 0.
  The I/O region is always 64 KB (pcitags.h, end), so every VGA port and
  the chip's 8514-style ports (`$42E8`...`$BEE8`) are inside it.
* `PRM_BoardOwner` (0x6EDA0005) is NULL for a free board;
  `pci_obtain_card(dev)` (-186, A0) takes it, `pci_release_card` (-192)
  gives it back (openpci.doc).
* `pci_read_config_word(reg, dev)` (-114, D0/A0) and
  `pci_write_config_word(reg, val, dev)` (-132, D0/D1/A0): the PCI
  command register (4) needs bit 0 (I/O) and bit 1 (memory) set or the
  chip answers in neither space (`vid_s3.cpp` 1337-1343, 2761-2768).
* On the box (Prometheus, openpci 40.16): I/O at `$40000000`, BAR 0 at
  `$5F800000`.

### 1.1 What is not reachable

A plain Trio64 has its enhanced (drawing engine) registers memory-mapped
only in the old VGA window, PCI address `$A8000` (`vid_s3.cpp` 2834;
`s3trio64_common.cpp` 122-126). openpci 40.16 translates addresses only
inside a device's own window, and WinUAE passes PCI memory accesses to a
card only inside its BAR, which openpci puts at the top of the bridge's
window. So that window cannot be reached on this box (seen 2026-11-28
with S3Trio64.card on Prometheus, FireStorm and Mediator 4000). The same
registers also exist as I/O ports, which is how the driver reaches the
drawing engine (§8).

## 2. Registers

VGA ports, as offsets in the I/O space: `$3C0` attribute index/data,
`$3C2` misc output (read at `$3CC`), `$3C3` video subsystem enable,
`$3C4/5` sequencer, `$3C6` DAC mask, `$3C8/9` DAC write index/data,
`$3CE/F` graphics controller, `$3D4/5` CRTC, `$3DA` status 1 (bit 3 =
vertical retrace; reading it resets the attribute flip-flop).

The CRTC is at `$3Dx` only with misc output bit 0 set; without it the
emulator answers at `$3Bx` (`vid_s3.cpp` 985-986).

### 2.1 Unlocking and identifying

* CR38 = `$48` opens CR2D-CR3F, CR39 = `$A5` opens CR40-CRFF, SR8 = `$06`
  opens SR9-SR1C (`chip_s3trio64.cpp` 3289-3291; the emulator takes SRD
  writes only with SR8 = 6, `vid_s3.cpp` 1016-1024).
* CR2D reads `$88`, CR2E `$11`, CR30 `$E1` on a Trio64
  (`vid_s3.cpp` 1247-1250, 2985-2986).

## 3. Setting a mode

### 3.1 Waking a cold card

No BIOS runs the card's ROM on an Amiga. `$3C3` = 1 enables the video
subsystem; misc output bit 0 puts the CRTC at `$3Dx`, bit 1 enables RAM.

### 3.2 Set once

| Register | Value | What | Source |
|---|---|---|---|
| CR31 | `$08` | enhanced memory mapping (bits 5-4: old display start bits 17-16, 0) | `chip_s3trio64.cpp` 3652; `vid_s3.cpp` 1071, 1346 |
| CR58 | `$13` | bit 4 linear addressing on, bits 1-0 = 3 the largest window | `chip_s3trio64.cpp` 3417; `vid_s3.cpp` 1375-1393 |
| CR59/CR5A | not written | the window's position: the same bits as PCI BAR 0, writing them moves the BAR | `vid_s3.cpp` 2740-2741, 2770-2777; `chip_s3trio64.cpp` 3448-3452 |
| CR53 | `$00` | bit 4 would turn on the `$A0000` register window | `vid_s3.cpp` 1415-1421 |
| CR40 bit 0 | 1 | opens the enhanced ports | `chip_s3trio64.cpp` 3497 |
| port `$4AE8` bit 0 | 1 | enhanced mode functions on | `chip_s3trio64.cpp` 3516-3519 |
| CR35, CR6A | 0 | bank 0 | `vid_s3.cpp` 1095-1113 |
| CR54 | bits 7-2 = `$18` | FIFO thresholds | `chip_s3trio64.cpp` 640 |
| CR60 | `$FF` | | `chip_s3trio64.cpp` 648, 3694 |
| SRA | `$40` | 2 MCLK memory writes (FPM RAM) | `chip_s3trio64.cpp` 3547 |
| SR18 | `$40` | 1 DCLK palette write cycle; bit 7 (clock doubling) off | `chip_s3trio64.cpp` 3548 |
| SRD, SR14 | 0 | | `chip_s3trio64.cpp` 3542-3543 |

SR9 bit 7 is left alone: it switches the chip to memory-mapped I/O only
(`vid_s3.cpp` 1008-1011).

### 3.3 The CRTC

The standard VGA registers CR0-CR18, horizontal values in 8-pixel
character cells (total - 5, display end - 1), vertical in lines
(total - 2, display end - 1), with the high bits in:

* **CR5D**: bit 0 horizontal total bit 8, bit 1 display end bit 8, bit 2
  blank start bit 8, bit 3 blank end + 64, bit 4 sync start bit 8, bit 5
  sync end + 32, bit 6 bit 8 of CR3B (`vid_s3.cpp` 1275-1280 for bits 0
  and 1; the others from `chip_s3trio64.cpp` 440-500).
* **CR5E**: bit 0 vertical total bit 10, bit 1 display end bit 10, bit 2
  blank start bit 10, bit 4 sync start bit 10, bit 6 line compare bit 10
  (`vid_s3.cpp` 1281-1285).
* **CR13** is the row length in 8-byte units, bits 9-8 of it in **CR51
  bits 5-4** (CR43 bit 2 is the older bit 8) (`vid_s3.cpp` 1286-1287;
  `vid_svga.cpp` 393, 719).
* CR3B: where the display FIFO starts fetching, used with CR34 = `$10`;
  CR3C: the interlace retrace position; CR42 bit 5 interlace
  (`chip_s3trio64.cpp` 448, 564, 652, 3677; `vid_s3.cpp` 1288).
* CR14 = `$40`, CR17 = `$C3`, CR18 = `$FF` (`chip_s3trio64.cpp`
  3624-3643). The emulator shows a picture only with CR17 bit 7 set, the
  screen not blanked (SR1 bit 5) and at least 80 pixels of width
  (`vid_svga.cpp` 25-29).
* CR9 bit 7 shows every line twice (`vid_svga.cpp` 406).
* CR33 = `$02`, with bit 5 (blank the whole border) in 8-bit modes;
  CR3A = `$35` (bit 4: 256 colours and up in enhanced mode - the emulator
  needs it and GR5 = `$40` for any packed-pixel mode, `vid_s3.cpp`
  1298-1299) (`chip_s3trio64.cpp` 371-376, 3662, 3675).
* GR5 = `$40`, GR6 = `$01`, GR7 = `$0F`, GR8 = `$FF`, the rest 0; attribute
  registers 0-15 = their index, AR10 graphics with 8-bit pixels
  (`chip_s3trio64.cpp` 3698-3734).

### 3.4 Pixel formats

| Depth | CR67 bits 7-4 | CR50 bits 5-4 | Bytes in VRAM |
|---|---|---|---|
| 8 | 0 | 0 | palette index |
| 15 | 3 | 1 | little-endian x1R5G5B5 |
| 16 | 5 | 1 | little-endian R5G6B5 |
| 32 | 13 | 3 | B, G, R, x |

(`vid_s3.cpp` 1089, 1175-1186; `chip_s3trio64.cpp` 1534.)

**15 and 16 bits run the horizontal counters at twice the values.** The
emulator halves the width it reads from CR1 in these modes and ignores
CR43 bit 7 (`vid_s3.cpp` 1305-1312). p96drivers leaves the values alone
and sets CR43 bit 7, "double all horizontal parameters"
(`chip_s3trio64.cpp` 416). The driver writes the doubled values itself
with CR43 bit 7 clear, which is the same thing to the chip and the only
form the emulator shows correctly. A real card has to confirm this.

At 32 bits the values are not doubled on a Trio64 (`vid_s3.cpp` 1318-1321;
`chip_s3trio64.cpp` 431-432).

### 3.5 Display start

CR0C/CR0D hold bits 15-0 and **CR69 bits 3-0** bits 19-16 of the start
address, counted in 4-byte units (`vid_s3.cpp` 1091-1093, 1274;
`vid_svga.cpp` 403, 815). So a screen starts on a 4-byte boundary.

### 3.6 Enhanced functions

Port `$4AE8` bit 0 = 1 after CR40 bit 0 = 1. p96drivers notes that bit 5
of this port turns on the `$A0000` register window and must stay clear
(`chip_s3trio64.cpp` 3499-3519).

## 4. The pixel clock

* Misc output bits 3-2 = 11 select the chip's PLL; 00 and 01 are the
  fixed 25.175 and 28.322 MHz (`vid_s3.cpp` 1433-1434).
* **SR12** = R << 5 | N, **SR13** = M: f = 14.318 MHz x (M + 2) /
  ((N + 2) x 2^R) (`vid_s3.cpp` 1435-1438).
* Limits: M + 2 from 3 to 129, N + 2 from 3 to 33, R 0-3, the VCO
  (before the division by 2^R) between 35 and 240 MHz
  (`s3ramdac.cpp` 32).
* Loading new values: p96drivers clears and sets SR15 bit 1
  (`s3ramdac.cpp` 130-136); its notes on the data book say bit 1 enables
  the load "delayed a small but variable amount of time" and bit 5
  produces an immediate one (`chip_s3trio64.cpp` 3386-3399). The driver
  sets bit 1 and pulses bit 5.
* Below 24.5 MHz p96drivers runs the PLL at twice the rate and sets
  **SR15 bit 4**, which halves it (`s3ramdac.h` 12; `s3ramdac.cpp`
  124-128). The emulator ignores SR15.
* Largest pixel clocks p96drivers uses: 135 MHz at 8 bits, 80 MHz at
  15/16 bits, 50 MHz at 32 bits (`chip_s3trio64.cpp` 146, 164-165).
  Above 67.5 MHz it shows 8-bit pixels two a clock (CR67 mode 1 with SR18
  bit 7 and SR15 bit 4 or 6; 395-407, 886). The driver does not use that
  mode yet and stops at 80 MHz, so 1280x1024 is not offered.

## 5. Palette

The Trio64's own DAC through the plain VGA ports, 6 bits a colour
(`vid_s3.cpp` 1028-1031: no external RAMDAC on a Trio).

## 6. Monitor power

SRD bits 5-4 control HSYNC and bits 7-6 VSYNC (01 = held low); SR1 bit 5
blanks the picture (`chip_s3trio64.cpp` 860, 1168; `vid_s3.cpp`
1019-1023).

## 7. Memory size

CR36 bits 7-5 say how much memory the card has (7 = 512 KB, 6 = 1 MB,
4 = 2 MB, 0 = 4 MB, 3 = 8 MB; `vid_s3.cpp` 2800-2812, 2869), but
p96drivers writes these bits itself after probing the memory
(`chip_s3trio64.cpp` 2842, 2900, 2936), so they cannot be relied on with
no BIOS run. The driver probes too: a value written at 1 MB or 2 MB that
appears at offset 0, or does not read back, is the end. A Trio64 has at
most 4 MB.

## 8. The drawing engine, through I/O ports

The 8514-style registers are 16-bit I/O ports; the emulator takes them a
byte at a time as well (port and port + 1), and a command starts when the
high byte of `$9AE8` is written (`vid_s3.cpp` 218-340). The driver writes
bytes, low byte first, so a bridge's byte order for 16-bit I/O does not
come into it.

| Port | Register |
|---|---|
| `$82E8` / `$86E8` | current Y / X (the source corner of a BitBlt) |
| `$8AE8` / `$8EE8` | destination Y / X |
| `$96E8` | width - 1 |
| `$9AE8` | write: command; read: status, bit 9 (bit 1 of `$9AE9`) = busy |
| `$A6E8` | foreground colour |
| `$AAE8` | write mask |
| `$BAE8` | foreground mix: bits 6-5 the source (1 = foreground colour, 3 = display memory), bits 3-0 the operation (7 = the source as it is) |
| `$BEE8` | indexed by bits 15-12: 0 height - 1, 1-4 scissors top, left, bottom, right, `$A` pixel control, `$D` and `$E` miscellaneous |

(`vid_s3.cpp` 222-340, 387-460, 536-555, 1538-1553, 1765-1790, 1811-1814,
2040-2046, 2124-2143.)

* Command `$4xxx` is a rectangle fill, `$Cxxx` a BitBlt; bit 4 draw, bit 0
  write, bit 5 X counts up, bit 7 Y counts up (`vid_s3.cpp` 2040, 2124,
  2157). A copy onto a later place in the same bitmap starts from the far
  corner with both bits clear.
* **The bitmap's width is fixed by CR50** bits 7, 6 and 0: `$00` 1024,
  `$01` 1152, `$40` 640, `$80` 800, `$81` 1600, `$C0` 1280 (and 2048 with
  CR31 bit 1); the pixel size is CR50 bits 5-4 (`vid_s3.cpp` 1078-1089;
  `chip_s3trio64.cpp` 1492-1535). A pixel's address is y x width + x, so a
  bitmap is drawn into only when its row length is one of these and its
  start is a whole number of rows and pixels into VRAM. Coordinates are
  12 bits (`vid_s3.cpp` 2044-2048).
* A 32-bit colour goes into its 16-bit register as two writes, low half
  first; which half is next is bit 4 of register `$E`, cleared by writing
  that register (and, in the emulator, by every command) (`vid_s3.cpp`
  335-339, 387-423). With bit 9 of `$E` set the register is 32 bits wide
  instead, which p96drivers uses through memory-mapped I/O
  (`chip_s3trio64.cpp` 1538-1540).
* Register `$D` holds 1 MB base offsets for source and destination
  (`vid_s3.cpp` 1828-1838); the driver keeps them 0.

## 9. Not used yet

* The engine's lines, pattern fills and colour expansion (text) with data
  from the CPU through `$E2E8`.
* The 64x64 sprite (CR45-CR4F; `vid_s3.cpp` 1120-1163): it has two
  colours, PrismD's pointer three.
* 8-bit pixels two a clock for more than 80 MHz (§4).
* Line compare for a split screen.
