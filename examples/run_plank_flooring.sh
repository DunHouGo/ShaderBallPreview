#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Reproducible example: detect the checked-in Poly Haven set and render the
# backdrop / lighting variants documented in examples/README.md.
#
#   ./examples/run_plank_flooring.sh            # uses out/build/macos-release/bin/sbp
#   SBP=./out/build/dev/bin/sbp ./examples/run_plank_flooring.sh
set -euo pipefail

cd "$(dirname "$0")/.."

SBP="${SBP:-out/build/macos-release/bin/sbp}"
if [[ ! -x "$SBP" ]]; then
    echo "error: '$SBP' not found. Build first, e.g.:" >&2
    echo "  cmake --preset macos-release && cmake --build --preset macos-release" >&2
    echo "or point SBP at your binary." >&2
    exit 1
fi

SET="examples/plank_flooring_04"
OUT="examples/out"
mkdir -p "$OUT"

echo "== detect =="
"$SBP" detect "$SET"

echo
echo "== default: solid backdrop, no floor (catalogue look) =="
"$SBP" render "$SET" --out "$OUT/plank_flooring_04_default.png" \
    --width 512 --height 512 --spp 16 --quiet

echo "== transparent backdrop (alpha PNG, floor auto-disabled) =="
"$SBP" render "$SET" --out "$OUT/plank_flooring_04_transparent.png" \
    --width 512 --height 512 --spp 16 --quiet --bg transparent

echo "== solid white backdrop =="
"$SBP" render "$SET" --out "$OUT/plank_flooring_04_white.png" \
    --width 512 --height 512 --spp 16 --quiet --bg-color F2F2F2

echo "== studio: gradient backdrop + floor + contact shadow =="
"$SBP" render "$SET" --out "$OUT/plank_flooring_04_studio.png" \
    --width 512 --height 512 --spp 16 --quiet --bg gradient --floor

echo "== low key lighting =="
"$SBP" render "$SET" --out "$OUT/plank_flooring_04_lowkey.png" \
    --width 512 --height 512 --spp 16 --quiet --bg gradient --floor \
    --key-intensity 0.15 --fill-intensity 0.05 --env-intensity 0.15 --exposure 1.2

echo "== hard side light, tiling 1 =="
"$SBP" render "$SET" --out "$OUT/plank_flooring_04_hardlight.png" \
    --width 512 --height 512 --spp 16 --quiet --bg gradient --floor \
    --key-azimuth 120 --key-elevation 12 --key-intensity 4.5 \
    --fill-intensity 0.05 --env-intensity 0.25 --tiling 1

echo
echo "== render from the cached config (no re-detection) =="
"$SBP" render "$SET/textures/plank_flooring_04.pbr.json" \
    --out "$OUT/plank_flooring_04_from_config.png" --spp 8 --quiet

echo
echo "== batch over the examples tree =="
"$SBP" batch examples --out "$OUT/batch" --width 256 --spp 8 --quiet --json | tail -8

echo
echo "done -> $OUT/"
ls -1 "$OUT"
