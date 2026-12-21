# Installing PrismRTG

Unpack the archive, open the `PrismRTG` drawer and double-click
**Install_PrismRTG** (the standard Amiga Installer). It

* finds the card,
* looks for an installed Picasso96 - its monitor files in `DEVS:Monitors`
  and its `Picasso96API.library` - lists what it found and asks:
  **back it up** (the files are moved to `SYS:Storage/Picasso96-parked`
  with a note of where each came from) or **leave it** (nothing is
  touched, and PrismRTG stays off). Nothing of Picasso96 is ever deleted,
* on a first install with Picasso96's settings on the Amiga, offers to
  switch on the same screen sizes and depths in PrismRTG (`PrismImport`;
  Picasso96's settings are only read),
* asks which PrismRTG screen Workbench should open on.

![The installer's Picasso96 question](installer-picasso96.png)

Reboot. Run Install_PrismRTG again on an installed PrismRTG and it asks:
**update** (the programs are replaced, your settings and the Workbench
screen are kept), **install afresh** (the settings start over and the
screen question is asked again) or **remove** (Picasso96 comes back out
of the backup drawer and the previous screen mode is put back). The
Picasso96 question is asked on every install, so a Picasso96 added later
is found too.

PrismRTG and Picasso96 cannot both be active on one Amiga: with Picasso96's
monitor files still in `DEVS:Monitors` (or its `rtg.library` in memory),
PrismD prints why and does not start. The product is called PrismRTG; its
files keep their short names (`PrismD`, `PrismPrefs`, the monitor file
`Prism`, the `PRISM:` screen modes).

| Installed file | What it is |
|---|---|
| `C:PrismD` | the driver, started at boot |
| `LIBS:Prism/*.driver` | separately loaded board backends |
| `DEVS:Monitors/Prism` | starts PrismD before Workbench opens |
| `SYS:Prefs/PrismPrefs` | settings editor |
| `C:PrismSetup`, `C:PrismProbe` | installer helper, board lister |
| `C:PrismImport` | Picasso96's screen sizes into PrismRTG's settings |
| `C:PrismUpdate` | the update check (PrismPrefs' Updates) |
| `LIBS:Picasso96API.library` | a small stub for programs that look for the file; the library itself is built into PrismD |
| `ENVARC:Prism.prefs` | the settings (plain text) |

`PrismBench` and `PrismTest` are in the drawer (and on the floppy) but not
installed; run them from there in a Shell.

If the screen stays dark: hold the left mouse button during boot, then use
PrismPrefs to switch a mode off, change its refresh rate or turn the
blitter off.

## Translations

PrismPrefs and PrismSetup take their texts from a locale.library catalog
when one is installed for your language (`LOCALE:Catalogs/<language>/
PrismRTG.catalog`), English otherwise; `SetEnv PRISMLANG <language>`
picks one for PrismRTG's tools alone. There are no translations yet:
[docs/translating.md](translating.md) says how to make one from
`catalogs/PrismRTG.cd`, and a partial one is welcome.

Back to the [README](../README.md).
