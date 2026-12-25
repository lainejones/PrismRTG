# Features

What PrismRTG does and how to set it. The settings are in `Prefs/PrismPrefs`;
the names in capitals are the same settings in `ENVARC:Prism.prefs`.

* [Screens and drawing](#screens-and-drawing)
* [PrismPrefs](#prismprefs)
* [Boot failsafe](#boot-failsafe)
* [Two boards at once](#two-boards-at-once)
* [Your own sizes](#your-own-sizes)
* [Oversized screens with autoscroll](#oversized-screens-with-autoscroll)
* [Picasso96's screen sizes](#picasso96s-screen-sizes)
* [Screen mode promotion](#screen-mode-promotion)
* [Chipset screens on the board](#chipset-screens-on-the-board)
* [Monitor power saving](#monitor-power-saving)
* [Gamma](#gamma)
* [The pointer](#the-pointer)
* [Video layers](#video-layers)
* [Screen dragging and picture-in-picture](#screen-dragging-and-picture-in-picture)
* [ARexx port](#arexx-port)
* [Update check](#update-check)

## Screens and drawing

* PrismRTG modes appear in Prefs/ScreenMode and ASL requesters (`PRISM:800x600 16bit` ...).
* Workbench 3.2 on the card at 8, 16, 24 and 32 bits, with colour icons.
  Both the OS's own `icon.library` and PeterK's `icon.library` 51.4 are
  used daily: the two real machines run PeterK's (which keeps its work
  bitmaps in fast RAM - PrismRTG draws into those itself), the emulated
  test machines the OS's.
* graphics.library drawing into PrismRTG screens, checked pixel-for-pixel
  against the native chipset (`PrismBench`: fills, lines, text, planar blits).
* cybergraphics.library 43 API: MultiView, AWeb and Amelinium show
  true-colour pictures. The newer calls are there too (1.1 beta 8):
  `WritePixelArrayAlpha` (ARGB pixels blended in by their alpha, times a
  global alpha), `BltTemplateAlpha` (the pen's colour through an 8-bit alpha
  mask: anti-aliased text) and `ProcessPixelArray` (brighten, darken, tint,
  blur, grey, negative, the two fades, gradients, set alpha, RGB shift).
  `cgxtest` checks them at 8, 16 and 32 bits; on a 256-colour screen the
  results go to the nearest pens. The public semaphore `cybergraphics.library`
  is there too, for programs that look for it before they open the library
  (SGrab).
* Picasso96API.library 2 (PrismRTG's own): bitmaps in any pixel format, mode
  lists and requester, screens, pixel arrays in every direct-colour format,
  board data, and picture-in-picture windows (through the compositor, see [screen dragging and picture-in-picture](#screen-dragging-and-picture-in-picture)).
  `p96test` checks every call, at 16 bits unless given `DEPTH=8`, `24` or `32`.
* Screens that don't fit in video memory page out to fast RAM; double
  buffering through `AllocScreenBuffer` / `ChangeScreenBuffer`.

## PrismPrefs

`Prefs/PrismPrefs`: which modes are offered, refresh rates, board,
blitter on/off, red and blue swapped in 256-colour palettes, the debug
log (off, on, or written at once for a machine that dies while starting),
and a **Test** button that shows a mode for ten seconds and comes back by
itself; also screen promotion, your own sizes, gamma, the software pointer,
dragging, video on the board, Sleep, Mirror chipset and the update check
(all described on this page). [PrismPrefs, tab by tab](prismprefs.md) has a
picture of each page and what every option does.

## Boot failsafe

Hold the left mouse button while booting and PrismRTG does
not start; a start that hangs is skipped automatically on the next boot.
The hang is detected with a flag file, `ENVARC:Prism.booting`;
`BOOTFLAG=` in `Prism.prefs` moves it (`BOOTFLAG=Work:Prism.booting`) or
disables it (`BOOTFLAG=OFF`), for example on a read-only boot volume.
PrismPrefs switches it off and on ("Boot failsafe", Other page).

## Two boards at once

From 1.1 beta 6, emulator-tested so far: with a ZZ9000
and a GBAPII++ (or Picasso II) in one machine, each on its own monitor,
PrismRTG drives both. The first board's modes are `PRISM:...` as before,
the second's `PRISM2:...` (ModeIDs `$7A01xxxx`); a program or ScreenMode
picks the board by picking a mode. Each board shows its own front screen,
the pointer is on the board of the screen in front, and dragging works on
both. Any two of the supported cards work, two of the same kind too. Either
can be the primary (the `PRISM:` modes, so Workbench): Board `Auto, swapped`
in PrismPrefs (`PRIMARY=SECOND`) makes the second board found the primary -
the status line names each board and its expansion address. `Auto, 1 board`
(`SECONDBOARD=OFF`) keeps to one board; with two, the Test button asks which
board shows the test picture.
Design: [docs/multi-board.md](multi-board.md).

## Your own sizes

The four "custom" entries in PrismPrefs' mode list,
`CUSTOM1=1152x864` .. `CUSTOM4=` in the prefs file: pick one, give it a
width (a multiple of 8) and a height, Set size, and Test shows it at
once; PrismD offers it after a restart, at every depth the board
manages. Whether a board can show a size is its driver's call: the
Cirrus family (Picasso II, GBAPII++, Piccolo, Spectrum) computes a VESA
GTF timing for any size up to 2048x1016 within its pixel clock, so an
unusual monitor's 1152x864 or 1360x768 works; the ZZ9000 (BlitterStudio
firmware 2.8.0 or later) sends a computed timing as a custom modeline,
with a pixel clock of 25 to 165 MHz and a width of 320 to 2560 (VESA GTF,
or CVT reduced blanking where GTF would need more than 165 MHz, so
1920x1200 at 60 Hz works and 2560x1600 does not); the same goes for the
refresh rates in PrismPrefs where a firmware size runs at another rate.
An older ZZ9000 firmware shows only its own sizes (720x576, 720x480,
640x512 and 1920x800 are in them but not in PrismRTG's list); a P96
card driver has its own.

## Oversized screens with autoscroll

A screen opened with
`SA_AutoScroll` and a size beyond its mode (a 1280x960 Workbench on a
640x480 monitor, say) gets a bitmap of that size, and the card shows a
mode-sized part of it; Intuition scrolls it when the pointer pushes an
edge, as on the chipset, with dragging on or off. The board must be able to
step rows by the larger pitch and have the memory: ScreenMode offers sizes
up to the largest of the mode's shape that it takes. The Cirrus family, S3
cards and the ZZ9000 can; a P96 card driver, the Z3660 or UAE's native board gets the
mode's size instead.

## Picasso96's screen sizes

From 1.1 beta 8, `C:PrismImport` reads
`DEVS:Picasso96Settings` and switches on in PrismRTG every size and depth
that was switched on there; sizes PrismRTG does not have become custom
sizes (up to four). The installer offers it on a first install. Timings
are not taken: the drivers make their own.

## Screen mode promotion

"Promote screens" in PrismPrefs (`PROMOTE=ON`)
opens a screen a program asks for on PAL, NTSC or another chipset
monitor on the board instead, in the smallest 256-colour mode that holds
it (a 320x200 game gets the 320x200 mode, a 640x256 one 640x400), at
the depth it asked for. The Programs list makes exceptions either way:
a program kept on the chipset with the switch on, or promoted with it
off (`KEEPPROG=` / `PROMOTEPROG=`, by command name or task name). The
screen is the mode's size, so a program that draws a 640x256 screen
edge to edge has a band left over; programs that bring their own bitmap
(`CUSTOMBITMAP`) or ask for more than 8 planes are left alone, and so
is Workbench itself (Prefs/ScreenMode puts it on the board).

## Chipset screens on the board

"Mirror chipset" in PrismPrefs (`MIRRORCHIPSET=ON`, off by default; from 1.1
beta 8): a chipset screen in front that promotion
left alone - a program with its own bitmap, one that writes the bitplanes
itself, or one on the Keep list - stays a real chipset screen, and the primary
board shows a copy of it, so it can be used on a card-only monitor. A lores
screen is shown at twice its size where a mode holds that (320x256 on 800x600).
PrismD converts the bitplane rows that changed every tick, follows the palette
(EHB too) and double buffering, and puts the pointer on the copy. HAM and dual
playfield screens stay on the chipset; copper colour changes within a frame and
sprites other than the pointer are not copied. Unlike Sleep, the switch is read
when PrismD starts: after Use or Save in PrismPrefs it takes effect at the next
reboot (PrismPrefs' status line says so).

Checked on the real GBAPII++ by reading the card's picture back: doubled bars
and rows, right.

## Monitor power saving

"Sleep" in PrismPrefs (`POWERSAVE=10` in the prefs file, minutes, 0 = never,
the default; from 1.1 beta 8): after that long
without a key or mouse event every board showing a picture goes dark, and
the next key or mouse move brings it back. On the Picasso II, GBAPII++,
Piccolo, SD64 and Spectrum the card turns its picture and both syncs off,
so a DPMS monitor goes to sleep, and so does the ZZ9000 with firmware 2.7 or
newer (the firmware's DPMS); on the others (Picasso IV, UAE, P96 cards, older
ZZ9000 firmware) PrismD shows black (a black palette at 256 colours, a cleared bitmap
deeper) and the monitor stays on. A program flipping its buffers keeps it
dark; a mode change wakes it. PrismPrefs' Use or Save takes effect at once.

Programs written for CyberGraphX can do it too (`CVideoCtrlTagList` with
`SETVC_DPMSLevel`), DPMSManager for one: standby, suspend and off, for the
board their screen is on. Such a sleep is the program's: a key or the mouse
does not end it by itself, the program does; so do `WAKE`, a mode change and
another screen coming to the front.

The monitor going to sleep has been checked in the emulator, not yet watched
on a real card.

## Gamma

"Gamma" in PrismPrefs (`GAMMA=1.4` in the prefs file, 0.5
to 2.5): every palette a board is given goes through the curve, so
256-colour screens and the Test picture brighten (above 1.0) or darken
(below) in the midtones. The DAC is where it applies: 16-bit and deeper
screens carry their colours in the pixels and are not touched. A ZZ9000
with BlitterStudio firmware newer than 2.9.1 applies the curve to its
whole picture instead, at every depth, while a PrismRTG screen is shown;
the Amiga's own video keeps the gamma the firmware had (ZZ9000.CFG's).

## The pointer

Boards without a working hardware pointer get one
drawn into the screen; "Soft pointer" in PrismPrefs (`SOFTWAREPOINTER=ON`) forces it.
It costs a few percent of drawing speed (WritePixel about 14%), and while a
program draws over the pointer itself it is taken away and comes back a
moment later.

Pointers can be up to 64x64. A pointer image bigger than the board's sprite
(the ZZ9000's and the Z3660's are 32x48; the Cirrus cursor is 64x64) is drawn by the
software pointer instead of being cut, so the large pointers of the OS
3.2 preferences, and programs' own through pointerclass, show whole.
A "Low Res" pointer of those preferences, as the standard one is, is drawn
double, two screen pixels a pixel, easier to see on a large screen. For the
small pointer choose High Res there (Prefs/Pointer) and Save.

## Video layers

For video players (overlay), PrismD carries its own
cgxvideo.library (CreateVLayerHandle, AttachVLayer, LockVLayer and the
rest, V42), and the Picasso96 PIP calls take the YUV 4:2:2 formats.
On a ZZ9000 with the BlitterStudio firmware (2.8 and later) a layer with
a colour key, in one of the firmware's YUV formats, on a 16- or 32-bit
screen is shown by the board itself, scaled at scan-out, and costs the
CPU nothing (`HWOVERLAY=OFF` in the prefs, "Video on board" in
PrismPrefs, turns that off). Everywhere else the player's frames (YCbCr
4:2:2, YUV 4:2:2, or 15/16-bit RGB) are converted on the CPU and scaled
into the window by the compositor every tick, ahead of a software
pointer; there colour keying is answered with a pen but not needed, the
layer's area is drawn over whatever the player painted. Tested with
FroggerNG (`DISPLAY=VLAYER` and `DISPLAY=P96`) on
the emulated ZZ9000 and GBAPII++; expect a 68030 to manage small
windows and an 060 full ones. The ZZ9000's firmware can convert YUV on
the card (OP_WRITE_YUV); handing it that work is on the backlog.

## Screen dragging and picture-in-picture

Screen dragging (`DRAGGING=ON`, off unless switched on) and
Picasso96 PIP windows go through a compositor that redoes only what
changed and copies the dragged screen with the card's blitter; a program
drawing on a dragged screen keeps most of its speed on a 68030. Off,
they cost nothing. Few programs have used it yet.

Screens are dragged up and down only, never sideways.
Vertical dragging composes the front and next RTG screen; native-chipset
screens cannot be mixed into the split, and a screen of another size than
the front one stays black while it is behind (a cut-off picture looked
worse). On a board that can show several bitmaps one above the other
(`setBands`, see [driver-development.md](driver-development.md)) nothing is
composed: each screen keeps its own depth and colours, and two screens
behind the front one can be seen, with a video layer the board shows itself on
any of them. A window as large as its screen cannot be dragged, as everywhere
on the Amiga: Intuition keeps windows inside the screen.

## ARexx port

The port is called `PRISM` (from 1.1 beta 8, needs RexxMast): `VERSION`, `BOARDS`,
`BOARD`, `VRAM`, `MODES`, `MODE <n>`, `MODEID <w> <h> <bits>`,
`TEST <w> <h> <bits> [hz]` / `TESTEND` (the Test picture), `POWERSAVE
[minutes]`, `SLEEP`, `WAKE`, `DARK`, `LOG [ON|OFF]`, `HELP`; a trailing `2`
asks about the second board. [docs/arexx.md](arexx.md) has them all
with an example.

## Update check

"Updates" in PrismPrefs (`UPDATES=GITHUB|MIRROR|BOTH`), then "Check now":
`C:PrismUpdate` asks GitHub's release API, or a mirror
(`MIRROR=https://host/dir/`, a directory with `latest.txt` holding
"version archive"), whether a newer release exists, and offers to
download it to T: and run its installer, which ends with the usual
reboot. Everything goes over HTTPS, so it needs a running TCP/IP stack
and AmiSSL 5 (or an SSL offload that answers to the AmiSSL API: the
tool keeps to the basic calls). The server's certificate is checked
against AmiSSL's (`AmiSSL:Certs`); without them the connection is made
unverified and the report says so. A beta sees pre-releases, a final
release only final ones. From a Shell: `PrismUpdate`, `PrismUpdate GET`.

Back to the [README](../README.md).
