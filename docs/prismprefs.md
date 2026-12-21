# PrismPrefs, tab by tab

`Prefs/PrismPrefs` is the settings window. It has four tabs; the status line and
the buttons at the bottom are the same on all of them. The names in capitals are
the same settings in the text file `ENVARC:Prism.prefs`.

## The buttons

| Button | What it does |
|---|---|
| **Save** | Keeps the settings. Reboot to use them. |
| **Use** | Keeps the settings until the next reboot only. PrismD, the driver, reads them when it starts, so apart from Sleep this changes nothing until PrismD is restarted. |
| **Test** | Shows the mode picked on the Modes tab for ten seconds, then asks whether it looked right. A key or a click ends it early. With two cards it asks which one to test. |
| **Defaults** | Puts every setting back to its default in the window. Nothing is kept until Save or Use. |
| **Cancel** | Closes the window and changes nothing. Esc does the same. |

**Everything here takes effect at the next reboot, after Save,** except Sleep,
which works at once, and Test and Check now, which use what is in the window.

The status line says which card PrismRTG found, or why it did not start, and
explains many of the settings as you change them. The **Edit** menu can also go
back to the settings last saved, or to the ones the window opened with.

## Modes

![PrismPrefs, the Modes tab](prefs-modes.png)

Which screen sizes PrismRTG offers in ScreenMode and to programs. Pick a line in
the list, then change it on the right. In the list, **on** means the mode is
offered, and **live** means the running PrismRTG has it now.

| Option | What it does |
|---|---|
| **Offered** | Untick it to take this mode away, for example one your monitor cannot show. The largest sizes and the 15-bit modes start switched off; tick them if you want them. |
| **Refresh** | The refresh rate: Default, 60, 70, 72 or 75 Hz. Use Test before saving another rate. |
| **Width**, **Height**, **Set size** | Your own size, for the four "custom" lines in the list. It is offered at every depth the card manages. The width is 320 to 4096 in steps of 8, the height 200 to 4096. Whether the card can show it depends on the card ([more](features.md#your-own-sizes)). `CUSTOM1=` to `CUSTOM4=` |

## Screens

![PrismPrefs, the Screens tab](prefs-screens.png)

| Option | What it does |
|---|---|
| **Promote screens** | A program that asks for a PAL, NTSC or other chipset screen gets one on the card instead. Off by default ([more](features.md#screen-mode-promotion)). `PROMOTE=` |
| **Programs** | The exceptions. Type a program's name in **Program**, then click **Promote** to always put its screens on the card, or **Keep** to always leave them on the chipset, whatever the switch above says. **Remove** takes a program off the list, which holds 16. `PROMOTEPROG=`, `KEEPPROG=` |
| **Drag screens** | Lets you pull a card screen down to see the one behind it. Experimental, and drawing is slower. Off by default ([more](features.md#screen-dragging-and-picture-in-picture)). `DRAGGING=` |
| **Soft pointer** | PrismRTG draws the mouse pointer itself. Try it if you see no pointer. It costs a few percent of drawing speed ([more](features.md#the-pointer)). `SOFTWAREPOINTER=` |

## Board

![PrismPrefs, the Board tab](prefs-board.png)

| Option | What it does |
|---|---|
| **Board** | Which card to use. **Auto** finds it, and uses two cards if there are two. **Auto, swapped** makes the second card the main one, with Workbench. **Auto, 1 board** uses only the first. The rest pick one driver by hand; **Other** is for a driver named with `BOARD=` in the prefs file. `BOARD=`, `PRIMARY=`, `SECONDBOARD=` |
| **2nd monitor** | With two cards: what the second one shows while no program has a screen on it. **Own screen** is an empty screen of its own, **Mirror** a copy of the first, **Span right** and **Span left** offer screens that stretch over both monitors, and **Off** shows the Amiga's own video. `SECONDMONITOR=` |
| **Use blitter** | The card does the drawing. On by default. Untick it only if you see drawing errors; the CPU then does it, slower. `BLITTER=` |
| **Swap red/blue** | For a card that shows red as blue on 256-colour screens. Off by default. `PALETTE=` |
| **Video on board** | The card shows video windows itself where it can, which today is the ZZ9000. On by default ([more](features.md#video-layers)). `HWOVERLAY=` |
| **Mirror chipset** | Shows a copy of a chipset screen on the card, for a setup where the monitor is only on the card. Off by default ([more](features.md#chipset-screens-on-the-board)). `MIRRORCHIPSET=` |

## Other

![PrismPrefs, the Other tab](prefs-other.png)

| Option | What it does |
|---|---|
| **Gamma** | Makes the midtones brighter (above 1.0) or darker (0.8). On 256-colour screens only, except on a ZZ9000 with firmware newer than 2.9.1, where it works at every depth ([more](features.md#gamma)). `GAMMA=` |
| **Sleep** | Minutes without a key or mouse move before the picture goes dark, up to 240. 0 is never, the default. Works at once after Save or Use ([more](features.md#monitor-power-saving)). `POWERSAVE=` |
| **Log** | A log for finding problems. **On** writes `T:PrismD.log`. **Sync** writes `SYS:PrismD.log` at once, line by line, for a machine that stops while starting; it is slow. `LOG=` |
| **Updates**, **Check now** | Where to look for a newer PrismRTG: GitHub, a mirror, or both. It only looks when you click Check now, and needs a TCP/IP stack and AmiSSL 5 ([more](features.md#update-check)). `UPDATES=` |
| **Boot failsafe** | A start that hangs is skipped at the next boot. On by default. With it off, holding the left mouse button during boot still skips PrismRTG ([more](features.md#boot-failsafe)). `BOOTFLAG=` |

Back to the [README](../README.md).
