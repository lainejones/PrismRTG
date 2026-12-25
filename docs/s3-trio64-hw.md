# S3 Trio64 and ViRGE on a PCI bridge: hardware notes

What the native `S3TRIO` driver (`src/drv_s3trio.c`) is written from.
Facts only; no code was taken over. The sources:

* **WinUAE** 6.0.2's S3 emulation (from PCem), `pcem/vid_s3.cpp`,
  `pcem/vid_svga.cpp`, `gfxboard.cpp`, `pci.cpp` (GPL-2.0). Line numbers
  below are this tree's. It is also the only "card" the driver has run on.
* **mheyer32/p96drivers**, commit `0e786af`, `s3trio64/` (no licence file:
  read for register numbers and values only). Its S3Trio64.card runs on
  real cards behind Amiga PCI bridges, so where it and the emulator
  disagree, both are written down.
* **xf86-video-s3virge**, the X.org ViRGE driver, commit `b5259f9`
  (MIT/X11; `src/s3v_driver.c`, `s3v_macros.h`, `regs3v.h`, `newmmio.h`)
  and **WinUAE** 6.0.2's `pcem/vid_s3_virge.cpp` (GPL-2.0), for the ViRGE
  (§9).
* **openpci.library 40.16** (Thomas Richter, Aminet
  `driver/other/openpci68k.lha`): `Development/openpci.doc`, `openpci.fd`,
  `Include/libraries/pcitags.h`.
* S3's data books, cited by section: the **Trio64 book**, *Trio32/Trio64
  Integrated Graphics Accelerators* (March 1995), the **ViRGE book**, *ViRGE
  Integrated 3D Accelerator* (86C325), and the **DX book**, *ViRGE/DX &
  GX 3D Accelerators* (preliminary), which lists what the 86C375/385
  change.
* **One real card** (§9.5): a Diamond Stealth 3D 2000 Pro, ViRGE/DX
  (86C375, PCI `5333:8A01` rev 1), 4 MB EDO, on an A4000 with a Z3660
  (68LC060) and a Firebird PCI bridge, openpci.library 40.16. What was
  read off it is marked "(measured)".

Status: the Trio64 and the plain ViRGE are **emulation only**: everything
marked "emulator" below has been seen to work in WinUAE. The ViRGE/DX has
run on the one real card above.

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
  and 1; the others from `chip_s3trio64.cpp` 440-500). The ViRGE book
  (§18) calls bit 3 "End Horizontal Blank bit 6" too.
  **Not so on a ViRGE/DX (measured):** the horizontal blank end is 6 bits
  (CR3 bits 4-0, CR5 bit 7), and the blank stops at the first count after
  its start whose low 6 bits match. With bit 3 set the blank ran on past
  that match: at 640x480x8 an end of 34 with bit 3 hid x < 280, the same
  end without it hid nothing. So the end must lie within 63 cells of the
  start, bit 3 stays clear, and a longer blanking interval keeps its tail
  as border. Bit 5 is taken to work the same way for the 5-bit sync end
  (a sync of exactly 32 cells ends on its first match without it).
* **Neither blank end matches on the last count** of a line or a frame
  (measured, ViRGE/DX; X.org's `vgaHW.c` calls such cores "KGA"). An end
  there is missed and the blank runs into the next line or frame: ends at
  the total - 1 hid x < 288, y < 12 at 640x480x8, x < 32, y < 115 at
  800x600x8 and x < 320, y < 37 at 1024x768x8. The driver ends both one
  count earlier.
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

### 5.1 The hardware sprite

The Trio64's 64x64 sprite is the mouse pointer. Sources: p96drivers'
`chip_s3trio64.cpp`, NetBSD's `grf_cv.c` (for facts only) and Amiberry's
`vid_s3.cpp`.

* The image is 1 KB, on a 1 KB boundary: 64 rows of 4 pairs of 16-bit
  words, an AND mask and an XOR mask. With CR55 bit 4 clear, each pixel is:

  | AND | XOR | |
  |---|---|---|
  | 0 | 0 | background colour |
  | 0 | 1 | foreground colour |
  | 1 | 0 | transparent |
  | 1 | 1 | inverted screen |

  That is one colour less than an Amiga pointer. P96 inverts the screen for
  the second pointer colour, which makes it almost invisible on mid grey.
  This driver merges the two most similar colours instead.
* NetBSD warns that writing to the image while it is visible can crash a
  Trio64. The driver keeps two images at the end of video memory, and only
  writes to the hidden one.

| Register | |
|---|---|
| CR45 bit 0 | sprite on; reading CR45 also restarts CR4A and CR4B at the low byte |
| CR46, CR47 | X position, high and low byte |
| CR48, CR49 | Y position, high and low byte; write CR48 last |
| CR4A, CR4B | foreground and background colour: a pixel in the screen's format, low byte first, or a pen number at 8 bits |
| CR4C, CR4D | address of the image, in KB |
| CR4E, CR4F | first column and row of the image to show |

In the doubled modes (320x200, 320x240) the driver leaves the sprite off and
PrismD draws the pointer. Amiberry before December 2026 doubles the pixels of
these modes but not the sprite's X position, and the sprite is untested in
them on WinUAE and on a real Trio64.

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

The probe's CPU writes reach memory only as a mode set leaves the chip:
SR2 (map mask) `$0F`, chain-4, and the graphics controller as in §3.3. A
cold ViRGE/DX came up with SR2 `$00`, GR1 `$0F`, GR3 `$1F`, GR5 `$1B`
(write mode 3) and GR8 `$9F` (measured): the first test write did not
read back and its 2 MB were taken for 1 MB. The driver sets them first.

## 8. The drawing engine, through I/O ports

The 8514-style registers are 16-bit I/O ports, and the driver reads and
writes them as such, as the Trio32/Trio64 data book (March 1995, chapters
13 and 18) does in all its examples; it does not say that byte accesses
work. The emulator takes bytes too (port and port + 1, a command starting
when the high byte of `$9AE8` is written; `vid_s3.cpp` 218-340), and an
earlier driver used them; on a real CyberVision 64 that drew garbage
(issue #72).

The byte order of a 16-bit access is the bus's:
* A **CyberVision 64** passes it to the chip with its value as it is, with
  the byte swap bits clear (§10). The Linux and NetBSD drivers drive the
  engine that way, and Amiberry's CV64 does the same
  (`gfxboard_wput_io_gfxchip()`).
* A **PCI bridge** keeps each byte at its address, so the value is
  byte-swapped. p96drivers' S3Trio64.card does the same on real PCI cards,
  and so does Amiberry's Prometheus (`pci_io_wput()`).

The status (`$9AE8`, read) has bit 9 set while the engine draws and bit
10 when the command FIFO is empty. Bits 7-0 tell how full the FIFO is:
status bit n, register bit 8 - n, is 0 when at least n entries are free
(the Trio64's 13 entries continue in bits 15-11; the Trio32 has 8). Every
register write takes an entry, and so does every byte of pixel data
(§8.2). The original Trio64, as on the CV64, drops a write that finds the
FIFO full; later revisions (Trio64V+, V2) hold the bus with PCI retry
cycles instead. So the driver keeps count of the entries the last status
read showed free, up to 8, and when none are left reads the status again
until one is (X.org's `WaitQueue(1)`).

| Port | Register |
|---|---|
| `$82E8` / `$86E8` | current Y / X (the source corner of a BitBlt) |
| `$8AE8` / `$8EE8` | destination Y / X |
| `$96E8` | width - 1 |
| `$9AE8` | write: command; read: status (bit 9 busy, bits 7-0 FIFO, above) |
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
* So PrismD starts every bitmap at a multiple of its row length on this
  card (`PBF_ROW_ALIGN`). Before that, a blit as wide as the screen to or
  from a bitmap placed elsewhere ran over the end of the engine's rows and
  went to the CPU.
* The 16 mixes (S source, D destination): 0 `~D`, 1 `0`, 2 `1`, 3 `D`,
  4 `~S`, 5 `S^D`, 6 `~(S^D)`, 7 `S`, 8 `~(S&D)`, 9 `~S|D`, A `S|~D`,
  B `S|D`, C `S&D`, D `S&~D`, E `~S&D`, F `~(S|D)` (`vid_s3.cpp`
  7296-7345). They cover every minterm of two bitmaps; "invert the
  destination" is a rectangle fill with mix 0, which reads no source.
* Register `$D` holds 1 MB base offsets for source and destination
  (`vid_s3.cpp` 1828-1838); the driver keeps them 0.

### 8.1 Lines

Command `$2xxx` draws a Bresenham line from the current X, Y (`$86E8`,
`$82E8`). Bit 5 = X counts up, bit 6 = Y is the long axis, bit 7 = Y
counts up; `$96E8` is the length along the long axis, L, and L + 1 pixels
are drawn, both ends included. After each pixel the engine adds the
diagonal step (`$8EE8`) to the error term (`$92E8`) and steps the short
axis as well when the error term is >= 0, otherwise it adds the axial
step (`$8AE8`). All three are 14-bit two's complement. With S the short
delta: axial 2S, diagonal 2S - 2L, error term 2S - L gives PrismD's own
rule (after i steps the short axis has moved round(i x S / L), halves
rounded up, from the starting end; checked for every L up to 600).
(`vid_s3.cpp` 255-312, 1896-2030; Amiberry's 86Box copy steps on >= 0 for
the Amiga drivers too.)

### 8.2 Colour expansion (text)

With pixel control (`$BEE8` index `$A`) bits 7-6 = 10, a rectangle fill
takes its mix per pixel from bits the CPU sends: 1 the foreground mix,
0 the background mix (`$B6E8`; source 0 = the background colour `$A2E8`,
operation 3 = the destination left alone, 7 = the source). Command bit 1
selects one CPU bit per pixel; without it, 86Box (Amiberry, newer WinUAE)
draws only part of each byte at 16 and 32 bits. Command bit 8 makes the
fill wait for the data; bits 10-9 = 0 take it 8 bits at a time from the
pixel transfer port `$E2E8`, the leftmost pixel in bit 7, as in an Amiga
template. Each row starts with a new byte; the bits left over at
its end are dropped (`vid_s3.cpp` 557-592, 2041-2120). With 8-bit
transfers the data book has the data written as bytes; each takes a
command FIFO entry and is counted as in §8 (the emulator sets the status's
low byte only when the FIFO is full).
The pixel control goes back to 0 (foreground mix always) afterwards.

## 9. The ViRGE (86C325) and ViRGE/DX, /GX (86C375, 86C385)

The same driver takes these cards: PCI device `$5631` (ViRGE) and `$8A01`
(ViRGE/DX and /GX), with CR2D/CR2E holding the same two bytes
(`s3v_pciids.h`; `vid_s3_virge.cpp` 4024-4027, 4125-4128). The VGA core,
the CRTC with its S3 overflow bits, the palette DAC and the power bits
are the Trio64's (§2-§6). What differs:

**Status: the ViRGE has run in WinUAE ("Virge [PCI]", which is the
86C325), the ViRGE/DX on one real card (§9.5). The /GX lines are from
the X.org driver alone: WinUAE has no such card.**

### 9.1 The BAR and the registers

* BAR 0 is 64 MB. The frame buffer is at 0, and with **CR53 bit 3** set
  the chip's registers are at **+16 MB** (`$1000000`), 64 KB of them,
  little-endian ("new MMIO": `newmmio.h` 48-49; `vid_s3_virge.cpp`
  833-834). The driver writes them as 32-bit values with the bytes
  swapped. (+32 MB and +48 MB are big-endian views of the two, which the
  driver does not use.)
* A bridge that maps less than 16 MB + 64 KB of the BAR leaves the
  registers out of reach: the driver then has no blitter and no 32-bit
  modes, and says so.
* One-time set-up, from `S3VModeInit` and `S3VEnableMmio`: CR59/CR5A =
  bits 31-16 of the BAR ("some DX chipsets don't seem to do it
  automatically", `s3v_driver.c` 3525-3533); CR31 = `$8C`; CR53 = `$08`;
  CR58 = `$13` (linear, 4 MB window); CR66 = `$89` (enhanced mode; bit 1
  resets the engine and is pulsed once); CR63, CR54, CR65, CR43 = 0;
  CR40 bit 0 clear. Memory port controls at `$8200`-`$820C`: `$010400`,
  0, `$0808`, `$08080810` (`s3v_driver.c` 2752-2755).
* Nothing here runs the card's BIOS, which on a PC sets the memory size
  and type (CR36, SRA) and the memory clock (SR10/SR11). The driver sets
  them itself (§9.2, §9.5).
* **Memory size (ViRGE book §7, §17 SRA, §18 CR36).** CR36 bits 7-5 are
  strapped: 000 4 MB, 100 2 MB (the DX book §4 adds 110, 1 MB). 4 MB also
  need pin 50 as RAS1, the second bank's RAS: SRA bit 6, 0 at power-on.
  The driver tries 4 MB with RAS1, then 2 MB with pin 50 as it was, then
  the straps as they came, and keeps the first the memory test confirms.
  The ViRGE/DX then gets its one DRAM mode, 1-cycle EDO (CR36 bits 3-2 =
  00; 10 and 11 are reserved on the DX, DX book §4).

### 9.2 The pixel clock and the pixel formats

* The PLL is the Trio64's (SR12 = R << 5 | N, SR13 = M) with the VCO
  between **135 and 270 MHz** and R up to 3 (`S3VCommonCalcClock(...,
  1, 1, 31, 0, 3, 135000, 270000, ...)`, `s3v_driver.c` 3001, 3032). The
  /DX has a third R bit (`vid_s3_virge.cpp` 738) that is not needed.
  Below 16.9 MHz (320x200, 320x240) the driver runs the PLL at twice the
  rate and sets SR15 bit 4, as on the Trio64.
* Loading it: SR15 with bits 1-0 set, bit 5 pulsed, then SR15 = `$83`
  (two-cycle memory writes) (`s3v_driver.c` 1924-1928, 2697).
* **The bit 5 pulse loads the memory clock too**, from SR10/SR11 (ViRGE
  book §9.2): f = 14.318 MHz x (M + 2) / ((N + 2) x 2^R), SR10 = R << 5 |
  N, SR11 = M, N and M at least 1 (ViRGE book §9.1, §17). The chip
  powers up at 45 MHz (ViRGE book §9.2, §17), yet a cold ViRGE/DX reads
  SR10/SR11 as `$00`/`$00` (measured), so a load without writing them
  first sets 14.3 MHz (measured 14.06-14.55 MHz). The driver writes
  `$45`/`$56` (45.0 MHz) before every load. The DX book (§3.1.2) gives
  66 MHz as the most for 1-cycle EDO.
* CR67 bits 7-4: 0 = 8 bits, 3 = 15, 5 = 16, as on the Trio64, and
  15/16 bits take the horizontal counters at twice the values
  (`HorizScaleFactor`, `s3v_driver.c` 2570-2586; `vid_s3_virge.cpp`
  668-672).
* CR33 = `$20`, CR34 = `$10`, CR3A = `$95` (no PCI bursts), CR65 bits 5-3
  the blank delay: 0 at 8 bits, 2 at 16, 4 at 32 (`s3v_driver.c`
  3190-3215).
* /DX and /GX only: CR86 = `$80`, and the row length in 8-byte units
  again in CR91 and CR90 bits 2-0, with CR90 bit 7 set (`s3v_driver.c`
  3143-3149).

### 9.3 32-bit pixels: the streams processor

* Without it, CR67 = `$D0` is 24-bit packed pixels on the real chip. For
  4-byte pixels the X.org driver turns the streams processor on (CR67
  bits 3-2 = 11) and sets its primary stream to X.8.8.8
  (`s3v_driver.c` 3019-3030, `S3VInitSTREAMS` 3314-3384).
* The registers, at `$8180`-`$81FC` (`s3v_macros.h` 49-70), as
  `S3VRestoreSTREAMS` writes them: primary control `$07000000`, blend
  `$01000000`, secondary control `$03000000`, opaque overlay `$40000000`,
  primary start `$00010001`, primary size (width - 1) << 16 | height,
  primary stride = the row length in bytes (12 bits), secondary start
  `$07FF07FF`, secondary size `$00010001`, secondary stride 1, the rest 0.
  The FIFO control at `$8200` is `$10000` in this mode.
* **The display start is the primary stream's own** (`$81C0`, 22 bits, in
  bytes) while the streams processor is on, not CR69/CR0C/CR0D
  (`vid_s3_virge.cpp` 688-691, 1551-1553).

### 9.4 The drawing engine

* Only as memory-mapped registers; there are no 8514-style ports. Status
  at `$8504`: bit 13 set = idle (`regs3v.h` 274-278; `vid_s3_virge.cpp`
  990-994).
* A bitmap is a **base address** (`$A4D4` source, `$A4D8` destination;
  22 bits, multiples of 8) and a **row length** (`$A4E4`: destination <<
  16 | source; multiples of 8 up to `$FF8`), with 11-bit coordinates from
  there (`vid_s3_virge.cpp` 1701-1756). The driver puts the base at the
  rectangle's own first row, so any surface with such a row length can
  be drawn into.
* Size at `$A504`: (width - 1) << 16 | height. Source and destination
  corners at `$A508` and `$A50C`: x << 16 | y.
* The command at `$A500` starts the operation when its bit 0 (autoexecute)
  is clear, so it is written last. Bits 31-27: 0 BitBlt, 2 rectangle
  fill; bit 26 top to bottom, bit 25 left to right (clear: the corner
  given is the far one); bits 24-17 the ROP (`$CC` source, `$F0`
  pattern); bit 8 mono pattern; bit 5 draw; bits 4-2 the pixel size: 0 =
  1 byte, 1 = 2, 2 = 3 (`regs3v.h` 88-160; `vid_s3_virge.cpp` 268-306,
  2050-2330).
* A fill is the pattern ROP with the colour at `$A4F4` (pattern
  foreground) and both mono pattern words `$FFFFFFFF`.
* **No 4-byte pixels**: 32-bit screens are drawn by the CPU.

### 9.5 A real ViRGE/DX (measured)

The card of the sources list, its BIOS never run (an Amiga does not run
it). Read with small test programs through the same VGA ports; the
memory clock with the chip's own counter (SR14, SR16/SR17; ViRGE book
§9.4) timed against the Amiga's E clock.

* Untouched: misc output `$00`, so the CRTC answers at `$3Bx` until misc
  bit 0 is set (§2). CR2D/CR2E `$8A`/`$01`, CR2F `$01`, CR30 `$E1`.
* The straps: **CR36 `$FE`** (bits 7-5 = 111, not a 4 MB code; bits 3-2 =
  11, reserved on the DX), CR37 `$FF`, CR68 `$FF`; SRA `$00`; SR10/SR11
  `$00`/`$00`; the memory clock **45.05-45.14 MHz**.
* Under the driver: CR36 `$12`, SRA `$40`, **4096 KB** (only the first
  2 MB answer without SRA bit 6, and the old probe state found 1 MB).
* **The memory clock decides what the display can fetch.** With SR10/SR11
  loaded as `$00`/`$00` (14.3 MHz), 1024x768x16 (65 MHz x 2 bytes = 130
  MB/s) showed stale pixels from 512 bytes (one display FIFO of 64
  quadwords, DX book §4 MM8200) earlier on the same line; the frame
  buffer itself was right. 640x480x32 (101 MB/s) was clean. At 45.0 MHz
  (measured 44.93-45.03) and at 57.3 MHz (`$41`/`$2E`, 57.18-57.32)
  1024x768x16, 1280x720x16 and 800x600x32 are clean. CR54/CR60
  (arbitration), CR90 (fetch length), CR58 bit 7 and SRA bit 7 (RAS and
  write timing) and CR66's PCI disconnects made no difference.
* At 14.3 MHz palette reads (`$3C9`) gave `$FF` bytes and lost their
  place; at 45 and 57.3 MHz they read back exactly.
* Loading `$00`/`$00` again after a 57.3 MHz clock left the display
  blank until a power cycle, even with 45 or 50 MHz loaded after it.
  Values outside the ViRGE book's PLL range (its §9.1) are best never
  loaded.
* The picture is complete (first column 0, first row 0) at 8, 16 and 32
  bits with the blank ends of §3.3.

## 10. The CyberVision 64

A Zorro III board by Phase 5, with an S3 Trio64 and 2 or 4 MB of video
memory. Sources: NetBSD's `sys/arch/amiga/dev/grf_cv.c` and Linux's old
`drivers/video/cyberfb.c` (for facts only), p96drivers'
`s3trio64/card_cybervision64.cpp` and `chip_s3trio64.cpp`, and Amiberry's
`gfxboard.cpp`. Tested on a real CyberVision 64 in an A4000/040 (p96cts
passes at 800x600 at 8 and 16 bits, PrismBench at 640x480x8; 32 bits not
yet; issue #72, PR #73), and on Amiberry and WinUAE.

The autoconfig manufacturer ID is **8512**, the product ID **34**. Offsets
from the board's base address:

| Offset | |
|---|---|
| `$0040001` | control register (byte, write-only) |
| `$1400000` | frame buffer (4 MB) |
| `$2000000` | I/O ports (§2 and §8) |

Control register bits:

| Bit | |
|---|---|
| 2 | reset: 0 = hold the chip in reset |
| 3 | interrupt enable |
| 4 | monitor switch: 1 = RTG, 0 = native video |
| 5 | swap bytes in 16-bit words |
| 6 | swap bytes in 32-bit longwords |
| 7 | interrupt level: 1 = INT2, 0 = INT6 |

* **Byte swapping** affects the whole frame buffer, but there can be bitmaps
  of different depths in it. The driver leaves it off and uses little-endian
  pixel formats, as on PCI.
* **Initialization:** clear the control register, then set bit 2. Write
  `$10` to port `$46E8`, `$01` to `$102` and `$08` to `$46E8`. Continue with
  §3.1 and §3.2.
* **Frame buffer address:** the chip must have it at 4 MB. Set CR59 to `$00`
  and CR5A to `$40` before enabling linear addressing in CR58.
* **Memory clock:** set it in SR10 and SR11 (see §4), then pulse SR15 bit 0
  to load it. This driver uses 50 MHz, like NetBSD (which has an option for
  55 MHz). p96drivers uses 54 MHz. At 55 MHz and up, also set SR15 bit 7.
* **Monitor switch:** Amiberry before December 2026 ignores the control bit,
  and shows RTG whenever the chip's display is on (SR1 bit 5 clear). The
  driver changes both.
* **Chip ID:** on WinUAE versions that use PCem's S3 code, CR2E reads `$00`
  instead of `$11`, because `s3_cybervision_init()` in `pcem/vid_s3.cpp`
  doesn't set it. The driver checks CR30 (`$E1`) instead.

## 11. Not used yet

* The engine's pattern fills, and short-stroke vectors (`$9EE8`).
* The ViRGE's sprite.
* 8-bit pixels two a clock for more than 80 MHz (§4).
* Line compare for a split screen.
