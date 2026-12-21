# Known limits

* Tested daily on two machines by one person (the A4000 with a ZZ9000 and the
  A2000 with a GBAPII++); the Z3660 driver on its author's own card, and the
  Vampire and the MiSTer by users (see [the card tables](cards.md)). Treat it as early software.
* The Picasso II, Piccolo, Piccolo SD64, Spectrum, Graffity and Picasso IV (Zorro II and III) have only run in WinUAE.
  A real card can differ from its emulation (the GBAPII++ did, in three
  places). If 256-colour screens on a real Piccolo or Spectrum show red and
  blue exchanged, tick **Swap red/blue** in PrismPrefs.
* The installer's Remove path has been run in the emulator, not yet on a
  real machine.
* On the A2000 one unexplained crash was seen shortly after a cold boot;
  the boot failsafe recovered it and it has not been reproduced.
* No automatic monitor detection: [use the Test button](cards.md#monitor-detection).
* A P96 card driver runs through an adapter that supports linear frame buffers,
  not every P96 memory model ([docs/p96-drivers.md](p96-drivers.md)).
* HAM and dual-playfield screens are not
  [mirrored to the board](features.md#chipset-screens-on-the-board).
* A dragged screen shows other PrismRTG screens of the same size behind it, not
  chipset screens ([more](features.md#screen-dragging-and-picture-in-picture)).
* Monitor sleep works on some boards only; the others show black
  ([which](features.md#monitor-power-saving)).

Back to the [README](../README.md).
