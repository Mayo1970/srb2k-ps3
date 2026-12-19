#!/bin/bash
# Docker half of compile_kart_shaders.sh: assembly -> .vpo/.fpo -> embedded C header.
set -euo pipefail

OUT=build/kart_shaders
CGCOMP=${PS3DEV:?PS3DEV must name the PS3 toolchain root}/bin/cgcomp

"$CGCOMP" -a -v "$OUT/kart_vp.asm" "$OUT/kart_vp.vpo"
"$CGCOMP" -a -v "$OUT/kart_vp_model.asm" "$OUT/kart_vp_model.vpo"
for fp in kart_fp_default kart_fp_software kart_fp_software_tint kart_fp_water kart_fp_fog kart_fp_sky; do
	"$CGCOMP" -a -f "$OUT/$fp.asm" "$OUT/$fp.fpo"
done

python3 tools/ps3/embed_shaders.py src/ps3/gl/ps3gl_kart_shader_data.h \
	"$OUT/kart_vp.vpo:kart_vp_data" \
	"$OUT/kart_vp_model.vpo:kart_vp_model_data" \
	"$OUT/kart_fp_default.fpo:kart_fp_default_data" \
	"$OUT/kart_fp_software.fpo:kart_fp_software_data" \
	"$OUT/kart_fp_software_tint.fpo:kart_fp_software_tint_data" \
	"$OUT/kart_fp_water.fpo:kart_fp_water_data" \
	"$OUT/kart_fp_fog.fpo:kart_fp_fog_data" \
	"$OUT/kart_fp_sky.fpo:kart_fp_sky_data"
