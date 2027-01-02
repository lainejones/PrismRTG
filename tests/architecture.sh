#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Stefan Reinauer
# Copyright (C) 2026 Laine Jones
# Host test suite: builds each fixture with amiga-gcc and runs it as an
# AmigaOS CLI program under vamos (amitools). Guest exercisers that need a
# real Amiga boot are built, so they keep compiling, and reported as SKIP.
# Run inside WSL from the repository root:  sh tests/architecture.sh
# See tests/README.md.
set -eu
export PATH=/opt/amiga/bin:$PATH
CC=${CC:-m68k-amigaos-gcc}
VAMOS=${VAMOS:-$(command -v vamos || echo "$HOME/amitools-venv/bin/vamos")}
export CC VAMOS
OUT=out/tests
mkdir -p $OUT

# Fixtures include driver sources directly and define the library bases
# themselves, so nothing is opened beyond what vamos provides.
UNIT_FLAGS="-O2 -ffunction-sections -fdata-sections -Wl,--gc-sections -m68020-60 -noixemul \
 -Wall -Wextra -Wno-pointer-sign -Wno-missing-field-initializers -Wno-unused-parameter \
 -Wno-sign-compare -Isrc -Isrc/p96sdk"
GUEST_FLAGS="-O2 -m68020-60 -noixemul -Wall -Wno-pointer-sign -Isrc -Isrc/p96sdk"

run() {
    echo "== $1"
    "$VAMOS" --vols-base-dir $OUT/volumes -C 68020 -s 128 $OUT/$1
}

# ---- unit fixtures (vamos) ------------------------------------------
for name in boardops cirrus_limits zz_surfaces zz9000_modes zz9000_xacp z3660_modes z3660_switch z3660_blit z3660_sprite minimig_modes minimig_blit warp_modes uaegfx_driver render_replay damage row16 div shadow_upload friend_bitmaps gels \
            pointer_mode swpointer_move presentation pip_overlay driver_module card_pair; do
    extra=
    if [ "$name" = render_replay ]; then extra=src/p2c.S; fi
    if [ "$name" = uaegfx_driver ]; then extra=src/rtg_ops.c; fi
    $CC $UNIT_FLAGS -o $OUT/$name tests/$name.c src/boardops.c $extra
    run $name
done
sh tests/p96-adapter.sh
# the patches run on the calling program's stack: every chain under budget
sh tests/stack_audit.sh
# nothing a 68060 needs 68060.library for (PrismD can start before it)
sh tests/check060.sh

# ---- guest exercisers (build only) ----------------------------------
# Dedicated-boot tools use the same shared RTG implementation as PrismD.
G=$OUT/guest
mkdir -p $G/Drivers
for name in p96_guest uaegfx_guest; do
    $CC $GUEST_FLAGS -o $G/$name tests/$name.c src/boardops.c src/rtg_ops.c
done
$CC $GUEST_FLAGS -o $G/driver_guest tests/driver_guest.c
$CC $GUEST_FLAGS -o $G/driver_module_guest tests/driver_module_guest.c
$CC $GUEST_FLAGS -o $G/scroll_guest tests/scroll_guest.c
$CC $GUEST_FLAGS -o $G/shadow_guest tests/shadow_guest.c
# the test cards shadow_guest runs: uaegfx.card with one change each (shim_card.c)
SHIM_FLAGS="$GUEST_FLAGS -m68020 -nostartfiles -nostdlib -fno-toplevel-reorder -s"
$CC $SHIM_FLAGS -DSHIM_SOFTSPRITE -o $G/softsprite.card tests/shim_card.c
$CC $SHIM_FLAGS -DSHIM_OWNFREE -o $G/ownfree.card tests/shim_card.c
$CC $GUEST_FLAGS -DMODULE_CHECK -o $G/ModuleCheck tests/driver_module_guest.c src/driver_loader.c src/boardops.c
$CC $GUEST_FLAGS -o $G/Drivers/Fixture.driver tests/module_fixture.c
$CC $GUEST_FLAGS -DFIXTURE_NOT_FOUND -o $G/Drivers/FailedFixture.driver tests/module_fixture.c
$CC $GUEST_FLAGS -DPRISM_DRIVER_ABI=2 -o $G/Drivers/OldFixture.driver tests/module_fixture.c
# the driver template, as a board that is only fast RAM (ModuleCheck loads it)
CFLAGS="$GUEST_FLAGS" DRIVER_CFLAGS=-DTEMPLATE_FAKE OUT=$G/Drivers sh tools/mkdriver.sh TEMPLATE src/drv_template.c
echo "== SKIP p96_guest, uaegfx_guest: need uaegfx.card / UAE RTG in a dedicated WinUAE boot (built in $G)"
echo "== SKIP scroll_guest: needs PrismD running on a Prism Workbench (built in $G)"
echo "== SKIP shadow_guest: needs UAE RTG, softsprite.card / ownfree.card and no PrismD running (built in $G)"
echo "== SKIP driver_guest: needs C:PrismD, C:p96test and a board in a dedicated boot (built in $G)"
echo "== SKIP driver_module_guest + ModuleCheck: vamos has no CreateNewProc, so a driver"
echo "        process cannot be started on the host (built in $G with Drivers/*Fixture.driver)"
echo "All host tests passed."
