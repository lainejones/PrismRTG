# Building PrismRTG

Needs amiga-gcc (Bebbo) under WSL or Linux, and the submodule
`tools/GadToolsTabs` (PrismPrefs' tabs):

```sh
git submodule update --init
make -j$(nproc)
```

(`./build.sh` does the same.) Output goes to `out/`, the release drawer to
`out/pkg/PrismRTG`. `make drivers` builds only the board drivers, `make floppy`
and `make package` the release's `.adf` and `.lha` in `out/` (with the
`PrismCheck` kit's own `.lha`), `make check` runs
the host tests, `make clean` removes `out/`. The drawers are restaged
when anything in them changed. The icons are finished `.info` files in `dist/`.

## The programs and tools

| Tool | What it does |
|---|---|
| `PrismD` | The driver. `PrismD [BOARD=ZZ9000|PICASSO2|Z3660|P96|UAEGFX|S3TRIO|<name>] [P96CARD=file] [P96MONITOR=icon] [PREFS=file] [LOG]`; Ctrl-C removes its patches when no PrismRTG screen is open and no program holds a PrismRTG bitmap. P96 and UAEGFX contexts remain resident until reboot. |
| `PrismPrefs` | Settings editor. `FROM= USE SAVE TEST=<slot>` work without the window. |
| `Prism` (`out/PrismMon`) | `DEVS:Monitors` launcher with the boot failsafe. |
| `PrismSetup` | Installer helper: `DETECT`, `WBID=<id>` (Workbench mode by ModeID, e.g. `0102` = 800x600 16-bit; `WBMODE=<slot>` still works). |
| `PrismProbe` | Lists expansion boards and marks the ones PrismRTG can drive. `REPORT` (or a double-click on its icon) writes a report for a card PrismRTG doesn't find. Read-only. |
| `PrismUpdate` | Asks GitHub or a mirror whether a newer release exists and offers to fetch and install it: `GET`. |
| `PrismImport` | Picasso96's switched-on sizes and depths into `ENVARC:Prism.prefs`: `[FROM=file] [BOARD=name] [ONLY] [TEST]` (ONLY switches every other mode off, TEST writes nothing). |
| `cgxtest`, `arexxtest.rexx` | Checks of the CyberGraphX 43 calls (`MODEID=`) and of the ARexx port (`rx arexxtest.rexx`). |
| `mirrortest`, `muitime` | A chipset screen with its own bitmap, drawn into the planes (`DEPTH= EHB SECS= MOVE=`), for MIRRORCHIPSET; the time MUI takes to open a busy window (`N=`). |
| `PrismBench` | Benchmark and pixel-exactness checks: `MODEID=$7A00xxxx`, `LIST`. |
| `cgxbench` | Times Fill/Invert/Write/Read/ScalePixelArray at 8, 16, 24 and 32 bits and prints checksums of a fixed sequence of them, to compare two builds: `DEPTH=n NOVERIFY NOBENCH`. |
| `alphabench` | The same for the blending calls (WritePixelArrayAlpha, BltTemplateAlpha, ProcessPixelArray) at 8, 16 and 32 bits. |
| `PrismTest` | A driver on its own, without PrismD: loads `BOARD=NAME` (any `.driver`), sets a mode, draws a pattern, checks the driver's fills and copies against the CPU (`BLIT`). |
| `PrismScreen`, `PrismShow`, `PrismMouse`, `prismdiag` | Test clients: screens, pictures, pointer, display database dump. |
| `ddcprobe`, `zztime`, `iotime`, `memwhere`, `p2peek` | Hardware probes and timing tools. |

[docs/architecture.md](architecture.md) is the technical overview:
what runs, what is patched, and how a drawing call travels from a program
to the card. [docs/design.md](design.md) has how each part was
built, in order, and every measurement; [docs/zz9000-hw.md](zz9000-hw.md) and
[docs/cirrus-picasso2-hw.md](cirrus-picasso2-hw.md) and [docs/z3660-hw.md](z3660-hw.md) are the hardware
notes the drivers were written from.

Back to the [README](../README.md).
