# The CS-Lab Warp's RTG, as the WARP driver knows it

What `src/drv_warp.c` goes by. **No card has run the driver yet**: nothing
emulates this board, so everything below is checked against register
values only (`tests/warp_modes.c`) until a Warp owner reports.

## Sources

* Carlos Milán Figueredo's NetBSD driver, BSD 2-clause
  (<https://github.com/cmilanf/netbsd-amiga-warpgfx>): the boards, the
  timing and clock registers, both clock methods. Its PLL records are in
  `src/warp_pll.h` with his notice. His driver runs 16-bit modes on a
  Warp1260 with firmware 2296 and 3076.
* What CS-Lab's Picasso96 driver writes (`csgfx.card` 22.96 from firmware
  pack 2296, 30.76 from pack 3076): the display start, 8-bit and 32-bit
  modes, doubled modes, palette, sprite, blitter commands, the way back to
  the Amiga's picture. Facts only; no code was taken over.

## Boards

Manufacturer 5120 (`$1400`), Zorro III:

| Product | What | Size |
|---|---|---|
| 60 | the accelerator's fast RAM | 224 MB |
| 100 | frame buffer | 32 MB window, `csgfx.card` uses 24 MB |
| 101 | registers, 32-bit big-endian | 16 MB window, 64 KB used |
| 102 | boot ROM / flash (`warpATA.device`) | 16 MB |

## Registers (offsets into board 101)

| Offset | What |
|---|---|
| `$000` | display start: bytes from the start of the frame buffer / 16 |
| `$004` | `pitch << 22 \| (height / 2) << 11 \| row`: pitch = bytes per row of the bitmap shown / 16, row = bytes per row of the mode / 16 |
| `$008`, `$00c` | blitter source and destination: the 68k address of the first pixel |
| `$010`, `$014` | blitter source and destination `y << 16 \| x` |
| `$018` | blitter size `h << 16 \| w` |
| `$01c` | fill colour, the pixel as the 68k stores it |
| `$020` | blitter command: copy 1 / 5 / 9, fill 2 / 6 / 10 for 8 / 16 / 32-bit |
| `$024` | blitter status: busy while `& $19` is not 0 |
| `$028`, `$02c` | source and destination bytes per row |
| `$030` | `$2000` in a doubled mode, else 0 |
| `$038`-`$068`, `$400`, `$404` | template and pattern engine (text, patterns): not used yet |
| `$06c`-`$094` | line engine: not used yet |
| `$100`-`$118` | timing: h active, `active << 12 \| total`, `sync start << 12 \| sync end`, the same three vertical, `v total << 12 \| h total` |
| `$11c` | mode: bit 7 frame buffer (clear: the Amiga's picture), 6 doubled, 4 32-bit, 3 16-bit, 2 commit (written set, then clear), 1 negative h sync, 0 negative v sync |
| `$120`, `$124` | sprite x and y |
| `$128` | bit 0 sprite on, bit 1 sprite 32 pixels wide, bits 2-5 doubling (`$14` = x and y once) |
| `$12c`-`$134` | sprite colours 1-3, `$00RRGGBB` |
| `$200` | clock status: bit 1 locked, bit 2 the PLL interface is there, bit 0 a PLL access timed out |
| `$204` | clock control: `$10 \| slot` (firmware before 3076); bit 3 holds the PLL in reset (3076) |
| `$208` | bit 0 interrupt pending, bit 1 in the vertical sync |
| `$20c` | vertical blank interrupt (INT2): 3 on, 2 off; writing it again acknowledges |
| `$210`, `$214` | PLL register address and data (3076) |
| `$218` | read only (3076): top byte 1 and bit 0 = the Amiga's picture goes out in a 1920x1080 frame |
| `$800` | palette, 256 longs `$00RRGGBB` |
| `$c00`, `$c04` | sprite image, a long at a time; writing `$c04` goes back to its first long |
| `$5000` | firmware word; `csgfx.card` 30.76 wants at least `$01234569` |

## Modes

`csgfx.card` has a fixed table of sizes and never uses a monitor file's
timings. The driver offers, at 8, 16 and 32 bits:

| Size | Clock | Notes |
|---|---|---|
| 640x480, 800x600, 1024x768, 1280x720, 1280x1024, 1920x1080 | 25.175, 40, 65, 74.25, 108, 148.5 MHz | 60 Hz |
| 640x400 | 25.175 MHz | 70 Hz |
| 320x240, 320x200 | as 640x480, 640x400 | shown doubled |
| 1680x1050, 1360x768, 960x540 (doubled) | 119, 85.5, 148.5 MHz | firmware 3076 only |

Pixels: 8-bit with the palette, 16-bit R5G6B5 big-endian, 32-bit B,G,R,A.
Rows are whole 16 bytes.

The pixel clock is one of six fixed slots before firmware 3076 (25.175,
40, 65, 74.25, 108, 148.5 MHz). From 3076 the driver programs the FPGA's
PLL with 23 register records per clock, the ones `csgfx.card` 30.76
computes; it takes that way when the firmware word is new enough and the
clock status has the PLL bit, as `csgfx.card` does.

## The Amiga's own picture

With bit 7 of `$11c` clear the board shows the Amiga's video, in the frame
that is programmed: `csgfx.card` sets 1280x1024 at 108 MHz in its 32-bit
layout for it (1920x1080 at 148.4375 MHz when `$218` says so; the driver
uses its 148.5 MHz record there). The driver does the same for the monitor
switch and when it shuts down.

## Not known, or not done yet

* Whether an overlapping copy inside one bitmap is right in every
  direction: `csgfx.card` sends them all the same way, so the board must
  sort it out. `PrismTest BLIT` compares with the CPU.
* Text, patterns and lines on the board's engines (registers above).
* Oversized (autoscroll) screens: the display start moves in 16 bytes.
* The 32-pixel sprite format, and whether the sprite doubles with a
  doubled mode (the driver doubles its position, as `csgfx.card` does).
* The vertical sync flag with the interrupt off: if it never moves, the
  driver stops waiting for it.
