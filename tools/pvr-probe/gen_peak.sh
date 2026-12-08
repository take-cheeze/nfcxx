#!/bin/sh
# Compiles shaders/peak.comp into $1/peak_spv.h and the variant table $1/variants.h for vk_peak.
# Needs glslangValidator (run on the build host; the board needs no shader compiler).
set -e
out=$1
src=$(dirname "$0")/shaders/peak.comp
mkdir -p "$out"
: > "$out/peak_spv.h"
: > "$out/variants.h"
# add NAME NEED MACS_PER_OP CHAINS UNROLL DEFINES...
# NEED: 0 none, 1 shaderFloat16, 2 shaderInt16, 3 shaderInt8, 4 shaderIntegerDotProduct
add() {
	name=$1 need=$2 mpo=$3 ch=$4 rep=$5
	shift 5
	glslangValidator -V --target-env vulkan1.3 "$@" -DREP="$rep" --vn "spv_$name" -o "$out/gen_$name.h" "$src" >/dev/null
	cat "$out/gen_$name.h" >> "$out/peak_spv.h"
	rm "$out/gen_$name.h"
	echo "{ \"$name\", spv_$name, sizeof spv_$name, $ch * 4 * $rep * $mpo, $need }," >> "$out/variants.h"
}
add f32 0 1 8 1 -DV_F32
add f32mp 0 1 8 1 -DV_F32MP
add f16 1 1 8 1 -DV_F16
add i32 0 1 8 1 -DV_I32
add i16 2 1 8 1 -DV_I16
add i8 3 1 8 1 -DV_I8
add dot8 4 4 8 1 -DV_DOT8
add dot8sat 4 4 8 1 -DV_DOT8SAT
add emu8 0 4 8 1 -DV_EMU8
add u8f 0 4 8 1 -DV_U8F
add f32_c2u8 0 1 2 8 -DV_F32 -DCH2
add f32mp_c4u8 0 1 4 8 -DV_F32MP -DCH4
add f16_c4u8 1 1 4 8 -DV_F16MA -DCH4
add i32_c4u8 0 1 4 8 -DV_I32 -DCH4
for m in copy read; do
	M=$(echo $m | tr a-z A-Z)
	glslangValidator -V --target-env vulkan1.3 -DV_$M --vn spv_$m -o "$out/gen_$m.h" "$src" >/dev/null
	cat "$out/gen_$m.h" >> "$out/peak_spv.h"
	rm "$out/gen_$m.h"
done
