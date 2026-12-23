#!/bin/sh
# Build the host renderer and turn its frames into PNGs: tools/sim/render.sh [scene] [outdir]
set -e
here=$(cd "$(dirname "$0")" && pwd)
B=${SIM_BUILD:-/tmp/dialsim}
out=${2:-$here/out}
mkdir -p "$out"
cmake -S "$here" -B "$B" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$B" -j8 >/dev/null
SIM_OUT="$out" "$B/dialsim" "${1:-ring}" | while read -r f; do
    python3 -c "import sys;from PIL import Image;Image.open(sys.argv[1]).save(sys.argv[1][:-4]+'.png')" "$f" && rm "$f"
    echo "${f%.ppm}.png"
done
