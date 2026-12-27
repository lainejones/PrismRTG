#!/bin/sh
# mklha.sh - the release archive: out/PrismRTG-<release>.lha, the install
# drawer and its icon (PrismRTG.info, PrismRTG/...) as LhA unpacks them
# beside each other. PrismUpdate GETs this archive and unpacks it with C:LhA.
# With it out/PrismCheck-<release>.lha, the report kit, for the same release
# page: PrismUpdate passes it over, as its name doesn't begin with PrismRTG-.
# Run in WSL after mkpkg.sh and mkcheck.sh; needs a creating lha (LHa for UNIX, which
# amiga-gcc installs in /opt/amiga/bin; Lhasa only unpacks).
#
# SPDX-License-Identifier: GPL-3.0-only
set -e
cd "$(dirname "$0")/.."
PATH=/opt/amiga/bin:$PATH
L=${LHA:-lha}
VER=$(sed -n 's/^#define PRISM_RELEASE *"\(.*\)"/\1/p' src/prism.h)
"$L" --help 2>&1 | grep -q "^ *a  *Add" || { echo "mklha.sh: $L cannot create archives (Lhasa?); set LHA=" >&2; exit 1; }

# pack <stage> <drawer> <script that makes it>: <stage>/<drawer> and its icon
pack() {
    LHA_OUT=$(pwd)/out/$2-$VER.lha
    [ -d "$1/$2" ] || { echo "mklha.sh: no $1/$2 - run tools/$3 first" >&2; exit 1; }
    rm -f "$LHA_OUT"
    cd "$1"
    # files only, so LhA makes the drawers as it unpacks; -lh5- like the releases
    "$L" -aqo5 "$LHA_OUT" $2.info $(find $2 -type f | sort)
    cd - >/dev/null
    echo "mklha.sh: $LHA_OUT ($(wc -c < "$LHA_OUT") bytes)"
}

pack out/pkg PrismRTG mkpkg.sh
pack out/pkg-check PrismCheck mkcheck.sh
