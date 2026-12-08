#!/usr/bin/env bash
# The GC7000 instruction set tool (tools/gc7000, docs/notes/gc7000.md). Exits nonzero on failure.
#
#   tests/gc7000/run.sh                       cases.txt both ways, the refusals of refusals.txt
#   YAKOGL_TREE=dir tests/gc7000/run.sh       also: every instruction of yakogl's Mesa reference tables round-trips
#                                             (with each of its 128 bits flipped too), the opcode counts agree with
#                                             yakogl's own decoder, and the committed table is what the JSON gives;
#                                             and every shader of yakogl's table compiled from its GLSL by this
#                                             compiler gives the SPIR-V reference's outputs on the simulator; and
#                                             yakogl's gen_shader_table.py builds its table with `gc7000 etna-shc`,
#                                             every row of which gives the reference's outputs
# Needs g++, ninja; ruby for the table checks; python3 for yakogl's decoder; glslang and spirv-opt for the
# compiler check (each part skips without its tools).
cd "$(dirname "$0")/../.." || exit 1
ninja -C tools/gc7000 > /dev/null || { echo "gc7000: build failed"; exit 1; }
gc=build/gc7000
fail=0
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

# cases.txt: "D0 D1 D2 D3 | text"
grep -v '^#' tests/gc7000/cases.txt | while IFS='|' read -r hex text; do
  hex=$(echo $hex) text=$(echo "$text" | sed 's/^ //')
  got=$(echo "$text" | $gc asm - 2>&1 | tr -d ',' | sed 's/0x//g')
  [ "$got" = "$hex" ] || { echo "FAIL asm: $text -> $got, want $hex"; echo x >> "$out/bad"; }
  got=$($gc dis $hex)
  [ "$got" = "$text" ] || { echo "FAIL dis: $hex -> $got, want $text"; echo x >> "$out/bad"; }
done
n=$(grep -vc '^#' tests/gc7000/cases.txt)
[ -e "$out/bad" ] && fail=1 || echo "ok   cases.txt: $n instructions both ways"

# refusals.txt: "text ==> a part of the message the assembler must give"
grep -v '^#' tests/gc7000/refusals.txt | while IFS= read -r line; do
  text=${line% ==> *} want=${line##* ==> }
  got=$(echo "$text" | $gc asm - 2>&1 >/dev/null)
  rc=$?
  case "$got" in *"$want"*) [ $rc -ne 0 ] && continue ;; esac
  echo "FAIL refusal: '$text' gave '$got' (exit $rc), want '$want'"
  echo x >> "$out/rbad"
done
[ -e "$out/rbad" ] && fail=1 || echo "ok   refusals.txt: $(grep -vc '^#' tests/gc7000/refusals.txt) refused by name"

if [ -z "${YAKOGL_TREE:-}" ]; then
  echo "skip the reference tables (YAKOGL_TREE is not set)"
  exit $fail
fi
ref=$YAKOGL_TREE/tests/reference
tables=("$ref/vivante_blobs.rs" "$ref/vivante_blobs_st.rs" "$ref/gc_clear_shader.rs")
if $gc corpus --flips "${tables[@]}" > "$out/corpus"; then
  echo "ok   reference tables: $(sed -n 's/^instructions *//p' "$out/corpus") instructions round-trip; $(sed -n 's/.*bit flips: \([0-9]*\);.*/\1/p' "$out/corpus") bit flips"
else
  grep -v '^      ' "$out/corpus" | head -30
  fail=1
fi
if command -v python3 > /dev/null; then
  # yakogl's decoder reads vivante_blobs.rs and gc_clear_shader.rs: the same opcode for every instruction, counted
  python3 -I "$YAKOGL_TREE/tools/gc7000-isa/decode.py" --blobs | sed -n 's/^      \([a-z_0-9]*\) *\([0-9]*\)$/\1 \2/p' | sort > "$out/theirs"
  $gc corpus "$ref/vivante_blobs.rs" "$ref/gc_clear_shader.rs" | sed -n 's/^      \([a-z_0-9]*\) *\([0-9]*\)$/\1 \2/p' | sort > "$out/ours"
  if [ -s "$out/ours" ] && cmp -s "$out/ours" "$out/theirs"; then
    echo "ok   opcode counts equal to yakogl's tools/gc7000-isa/decode.py ($(wc -l < "$out/ours") opcodes)"
  else
    echo "FAIL opcode counts differ from yakogl's decoder:"; diff "$out/ours" "$out/theirs" | head; fail=1
  fi
else
  echo "skip yakogl's decoder (no python3)"
fi
if command -v ruby > /dev/null; then
  if scripts/gen-gc7000-isa.rb --check; then echo "ok   tools/gc7000/isa_tables.inc is what the JSON gives"; else fail=1; fi
fi
# the compiler: Mesa's program and ours each run on the simulator against the SPIR-V interpreter. What counts is
# that none of ours differs; how many compile, and how many of Mesa's the simulator models, are printed.
if command -v ruby > /dev/null && command -v "${GLSLANG:-glslang}" > /dev/null && command -v "${SPIRV_OPT:-spirv-opt}" > /dev/null; then
  scripts/gc7000-yakogl-table.rb "$ref/vivante_blobs.rs" "$out/table" > /dev/null || { echo "FAIL converting the table"; exit 1; }
  if $gc check "$out/table" > "$out/check"; then
    echo "ok   compiler: $(sed -n 's/^  ours agrees: *//p' "$out/check") of $(sed -n 's/^shaders \([0-9]*\).*/\1/p' "$out/check") shaders agree with the reference, $(sed -n 's/^  ours refused: *//p' "$out/check") refused by name (Mesa's agree: $(sed -n "s/^  Mesa's program on the simulator agrees: *//p" "$out/check"))"
  else
    cat "$out/check"; fail=1
  fi
else
  echo "skip the compiler check (needs ruby, glslang and spirv-opt)"
fi
# yakogl's own table generator with this compiler as its etna_shc (in a copy: it writes tests/reference), and its
# rows run on the simulator against the reference: every row it makes must agree
if command -v ruby > /dev/null && command -v python3 > /dev/null && command -v "${GLSLANG:-glslangValidator}" > /dev/null &&
   command -v "${SPIRV_OPT:-spirv-opt}" > /dev/null; then
  mkdir -p "$out/yk/tools" "$out/yk/tests/reference"
  cp -r "$YAKOGL_TREE/tools/vivante" "$YAKOGL_TREE/tools/shaders" "$out/yk/tools/"
  printf '#!/bin/sh\nexec %s etna-shc "$@"\n' "$PWD/$gc" > "$out/etna-shc" && chmod +x "$out/etna-shc"
  (cd "$out/yk" && ETNA_SHC="$out/etna-shc" python3 -I tools/vivante/gen_shader_table.py --new-reference) > "$out/gen" 2>&1
  made=$(sed -n 's/^\([0-9]*\/[0-9]*\) shaders in the table.*/\1/p' "$out/gen")
  if [ -n "$made" ] && scripts/gc7000-yakogl-table.rb "$out/yk/tests/reference/vivante_blobs.rs" "$out/ourtab" > /dev/null &&
     $gc check --mesa-only "$out/ourtab" > "$out/ourcheck" && grep -q "differs or stops: *0$" "$out/ourcheck"; then
    echo "ok   yakogl's gen_shader_table.py with gc7000 etna-shc: $made shaders in the table, $(sed -n "s/^  Mesa's program on the simulator agrees: *//p" "$out/ourcheck") of its rows agree with the reference"
  else
    tail -5 "$out/gen"; cat "$out/ourcheck" 2>/dev/null; fail=1
  fi
else
  echo "skip yakogl's table generator (needs ruby, python3, glslangValidator and spirv-opt)"
fi
exit $fail
