#!/bin/bash
# Rebuilds src/ps3/gl/ps3gl_kart_shader_data.h. Run from the repo root in Git Bash:
# host cgc.exe (Cg 3.1, 32-bit) makes assembly, cgcomp -a in the PS3 Docker image makes the binaries.
set -euo pipefail

CGC=${CGC:-"/c/Program Files (x86)/NVIDIA Corporation/Cg/bin/cgc.exe"}
IMAGE=${IMAGE:-mayo2853/ps3dev-latest:latest}
SRC=src/ps3/gl/shaders
OUT=build/kart_shaders

if [[ ! -x $CGC ]]; then
	printf 'cgc.exe not found: %s\n' "$CGC" >&2
	exit 1
fi

mkdir -p "$OUT"
"$CGC" -profile vp40 -o "$OUT/kart_vp.asm" "$SRC/kart_vp.vcg"
"$CGC" -profile vp40 -o "$OUT/kart_vp_model.asm" "$SRC/kart_vp_model.vcg"
for fp in kart_fp_default kart_fp_software kart_fp_software_tint kart_fp_water kart_fp_fog kart_fp_sky; do
	"$CGC" -profile fp40 -I"$SRC" -o "$OUT/$fp.asm" "$SRC/$fp.fcg"
done

export MSYS_NO_PATHCONV=1
docker run --rm -v "$(pwd -W 2>/dev/null || pwd):/src" -w /src "$IMAGE" bash tools/ps3/assemble_kart_shaders.sh
