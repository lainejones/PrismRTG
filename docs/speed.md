# Speed against Picasso96

These measurements are from October 2026: PrismRTG 1.0 to the main branch
before 1.1 beta 9 on the A4000, 1.1 beta 9 on the A2000. Later releases
have not been measured against Picasso96 again.

Same machine, same card, same benchmark (`PrismBench`), operations per
second, higher is better. Picasso96 is the release from Individual
Computers (rtg.library 43.760 of 18 December 2025) with each card's own
driver. Run-to-run noise is about 5%.

These are a handful of drawing operations on two cards, and they say nothing
about everything else Picasso96 does and PrismRTG does not: a long list of
cards, picture-in-picture, years of tested compatibility. Picasso96 may well
make different trade-offs for good reasons. `PrismBench` is included, so
anyone can repeat the measurements on their own machine.

## A4000, 68060, ZZ9000 - 800x600, 8-bit

PrismRTG 1.0 as released (5 October 2026); Picasso96 measured on the same
machine two days earlier. The three right-hand columns were measured on
14 and 15 October, each against its neighbour over four boots (two runs per
boot, mean shown): 1.0.2, 1.1 beta 8, and the main branch after beta 8,
which builds short text's template a glyph column at a time and writes the
ZZ9000's command fields in pairs. Speeds vary by up to 5-10% from one boot
to the next on this machine, so only the differences larger than that mean
much.

Beta 8 was about 9% behind 1.0.2 on 4-character text and a few percent on
lines and scrolling. Profiling on the A4000 put most of the text loss in one
loop that stalled the 68060 (an index loaded just before it was used); the
main branch is level with 1.0.2 there and ahead on long text, small fills
and lines. ScrollRaster is still about 4% behind 1.0.2, and the
bitmap-to-screen blit moves by 5-10% with where the compiler places the
code, so read its column as noise. Beta 9 adds more on top of that main
branch (text, ScrollRaster and ClipBlit, measured on the A2000 below and on
the emulator) and has not been timed on the A4000 yet. How the betas before
lost speed and won it back is in [docs/design.md](design.md).

| Test | Picasso96 | PrismRTG 1.0 | 1.0.2 (14 Oct) | 1.1 beta 8 | main before beta 9 (15 Oct) |
|---|---|---|---|---|---|
| RectFill 100x100 | 19,933 | **22,046** | **21,506** | **21,782** | **22,091** |
| RectFill 8x8 | 26,148 | **35,484** | **35,466** | **38,429** | **40,316** |
| Text, 40 characters | 4,894 | **5,387** | **5,498** | **5,251** | **5,928** |
| Text, 4 characters | 9,844 | **15,433** | **16,242** | **14,646** | **16,765** |
| ClipBlit 200x100 | 5,493 | **8,695** | **8,616** | **8,353** | **8,629** |
| ScrollRaster 400x100 | 5,520 | **11,149** | **10,734** | **10,230** | **10,313** |
| Line, ~390 pixels | 18,134 | **26,761** | **26,760** | **25,520** | **28,119** |
| WritePixel | 92,941 | **117,717** | **117,898** | **118,233** | **118,017** |
| Planar blit 64x32 (icons) | 241 | **1,007** | **1,009** | **999** | **993** |
| Bitmap-to-screen blit 64x32 | 11,178 | **24,271** | **23,499** | **25,638** | **23,972** |

16-bit and 32-bit show the same pattern (WritePixel at 32-bit: 92,875 /
99,498). Screen flips (`ScreenToFront` between two PrismRTG screens) run at
25-33 a second against 50 for two native screens: one extra frame per flip.

## A2000, 68030 at 50 MHz, GBAPII++ - 640x480

PrismRTG 1.1 beta 9 measured on 15 October 2026, Picasso96 on 4 October,
same machine and card.

| Test | P96 8-bit | **PrismRTG 8** | P96 16-bit | **PrismRTG 16** |
|---|---|---|---|---|
| RectFill 100x100 | 3,902 | **4,028** | 2,865 | 2,814 |
| RectFill 8x8 | 5,094 | **6,815** | 4,918 | **6,692** |
| Text, 40 characters | 1,343 | **1,781** | 1,280 | **1,756** |
| Text, 4 characters | 2,678 | **3,519** | 2,619 | **3,405** |
| ClipBlit 200x100 | 1,107 | **1,401** | 652 | **723** |
| ScrollRaster 400x100 | 698 | **811** | 383 | **402** |
| Line, ~390 pixels | 1,805 | **2,404** | 1,488 | **1,867** |
| WritePixel | 14,646 | **22,534** | 14,206 | **21,792** |
| Planar blit 64x32 (icons) | 306 | **345** | 160 | **165** |
| Bitmap-to-screen blit 64x32 | 2,378 | **3,784** | 2,025 | **2,987** |

True colour on the GBAPII++ comes in two formats, and they trade off:

| Test | P96 "24" | PrismRTG 24-bit | PrismRTG 32-bit |
|---|---|---|---|
| RectFill 100x100 | 1,001 | 758 | **1,450** |
| Text, 40 characters (JAM1) | 416 | 298 | **1,530** |
| Text, 40 characters (JAM2) | 214 | 204 | **1,522** |
| ClipBlit 200x100 | 406 | **428** | 300 |
| ScrollRaster 400x100 | 213 | 182 | 161 |
| WritePixel | 13,718 | **19,692** | **20,009** |
| Planar blit 64x32 (icons) | 108 | 103 | **123** |

The chip's blitter can fill and draw text at 32 bits but not at 24, and it
copies about the same number of bytes per second in either format. So
32-bit is much faster for text and fills, and 24-bit is about a quarter
faster for copies and scrolling because each pixel is smaller. Both are
offered; choose in Prefs/ScreenMode. Picasso96 was measured in its 24-bit
mode only.

Back to the [README](../README.md).
