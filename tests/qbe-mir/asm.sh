#!/usr/bin/env bash
# The assembler of qbemir's inline asm (docs/notes/qbe-mir.md, "Inline asm"): tools/qbe-as in process on x86-64,
# aarch64 and riscv64, and cc for what it refuses, for QBEMIR_AS=gas and without libqbe-as.so. Each way gives the same result.
#   tests/qbe-mir/asm.sh                    build first: scripts/setup-qbe-mir.sh; QBEMIR_ARCH: arch.sh
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
case $qmarch in
x86_64) body=('	leal 2(%rdi), %eax' '	addl counter(%rip), %eax' '	ret') ;;
aarch64) body=('	add w0, w0, #2' '	adrp x1, counter' '	ldr w1, [x1, #:lo12:counter]' '	add w0, w0, w1' '	ret') ;;
riscv64) body=('	addiw a0, a0, 2' '	lla a1, counter' '	lw a1, 0(a1)' '	addw a0, a0, a1' '	ret') ;;
*) echo "qbe-mir asm: skipped (x86-64, aarch64 and riscv64 only)"; exit 0 ;;
esac
head=('.weak __pathb_asm_t' '.type __pathb_asm_t, @function' __pathb_asm_t:) tail=('.size __pathb_asm_t, .-__pathb_asm_t')
odd='.psize 60'   # a directive qbe-as refuses
if [ "$qmos" = Darwin ]; then
  head=('.globl ___pathb_asm_t' '.weak_definition ___pathb_asm_t' '.p2align 2' ___pathb_asm_t:) tail=()
  body=('	add w0, w0, #2' '	adrp x1, _counter@PAGE' '	ldr w1, [x1, _counter@PAGEOFF]' '	add w0, w0, w1' '	ret')
  odd='.linker_option "-lSystem"'
fi
qm=$qmdir
[ -x "$qm/qbemir-run" ] && [ -f "$qm/libqbe-as.so" ] ||
  { echo "qbe-mir asm: build/qbe-mir/{qbemir-run,libqbe-as.so} is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
d=$(mktemp -d) ok=0 failed=0
trap 'rm -rf "$d"' EXIT
mkdir "$d/bin"
printf '#!/bin/sh\necho run >> "%s"\nexec %s "$@"\n' "$d/cc.log" "$(command -v ${CC:-cc})" > "$d/bin/cc"
chmod +x "$d/bin/cc"

il() { # il FILE EXTRA...: main returns 42 through a helper; EXTRA: more lines of its text
  local f=$1; shift
  { echo "# pathb-text $(printf '%s\n' .text "${head[@]}" "${body[@]}" ${tail[@]+"${tail[@]}"} "$@" | base64 | tr -d '\n')"
    printf '%s\n' 'data $counter = { w 30 }' 'export function w $main() {' '@start' '	%r =w call $__pathb_asm_t(w 10)' '	ret %r' '}'
  } > "$d/$f"
}
il plain.ssa
il listing.ssa "$odd"

check() { # check NAME FILE qbe-as|cc [VAR=VALUE...] [-- ARG...]
  local name=$1 file=$2 want=$3 got log; shift 3
  local vars=(QBEMIR_AS_DEBUG=1)
  while [ $# -gt 0 ] && [ "$1" != -- ]; do vars+=("$1"); shift; done
  [ $# -eq 0 ] || shift
  rm -f "$d/cc.log"
  log=$(cd "$d" && env -u CC PATH="$d/bin:$PATH" "${vars[@]}" ${qmexec[@]+"${qmexec[@]}"} "$run" "$@" "$file" 2>&1); got=$?
  local ran=qbe-as; [ -e "$d/cc.log" ] && ran=cc
  case $log in *"inline asm: $want"*) ;; *) ran="$ran, but says [$log]" ;; esac
  if [ $got = 42 ] && [ "$ran" = "$want" ]; then ok=$((ok+1)); else echo "FAIL $name: status $got, assembled by $ran"; failed=$((failed+1)); fi
}
run=$qm/qbemir-run
check "in process" plain.ssa qbe-as
check "in process, eager" plain.ssa qbe-as -- --eager
check "in process, sljit" plain.ssa qbe-as -- --sljit
check "refused" listing.ssa cc
check "QBEMIR_AS=gas" plain.ssa cc QBEMIR_AS=gas
mkdir "$d/cache"
check "code cache" plain.ssa qbe-as -- --cache "$d/cache"
check "code cache, second run" plain.ssa qbe-as -- --cache "$d/cache"
# without the library: a copy of qbemir-run that looks for it where there is none
LC_ALL=C sed "s,$qm/libqbe-as.so,$qm/libqbe-no.so,g" "$qm/qbemir-run" > "$d/run"
chmod +x "$d/run"
[ "$qmos" != Darwin ] || codesign -f -s - "$d/run" 2>/dev/null   # (its signature was of the bytes changed)
run=$d/run
check "no library" plain.ssa cc
echo "qbe-mir asm: $ok passed, $failed failed"
[ "$failed" -eq 0 ]
