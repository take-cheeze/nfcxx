#!/usr/bin/env bash
# Who assembles inline asm for tools/pathb-jit (docs/notes/pathb-jit.md, "Inline asm"): tools/qbe-as in process, and cc for what it refuses and
# for PATHB_JIT_AS=cc. The result is the same.
#   tests/pathb-jit/asm.sh      PATHB_JIT_ARCH: tests/pathb-jit/arch.sh
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/pathb-jit/arch.sh"
case $jitarch in
x86_64) body=('	leal 2(%rdi), %eax' '	addl counter(%rip), %eax' '	ret') ;;
aarch64) body=('	add w0, w0, #2' '	adrp x1, counter' '	ldr w1, [x1, #:lo12:counter]' '	add w0, w0, w1' '	ret') ;;
riscv64) body=('	addiw a0, a0, 2' '	lla a1, counter' '	lw a1, 0(a1)' '	addw a0, a0, a1' '	ret') ;;
esac
head=('.weak __pathb_asm_t' '.type __pathb_asm_t, @function' __pathb_asm_t:) tail=('.size __pathb_asm_t, .-__pathb_asm_t')
odd='.psize 60'   # a directive that qbe-as refuses
if [ "$jitos" != Linux ]; then
  head=('.globl ___pathb_asm_t' '.weak_definition ___pathb_asm_t' '.p2align 2' ___pathb_asm_t:) tail=()
  body=('	add w0, w0, #2' '	adrp x1, _counter@PAGE' '	ldr w1, [x1, _counter@PAGEOFF]' '	add w0, w0, w1' '	ret')
  odd='.linker_option "-lSystem"'
fi
printf '#!/bin/sh\necho run >> "%s"\nexec %s "$@"\n' "$tmp/cc.log" "$(command -v "$CC")" > "$tmp/cc"
chmod +x "$tmp/cc"
il() {   # il FILE EXTRA...: main returns 42 through a helper; EXTRA: more lines of its text
  local f=$1
  shift
  { echo "# pathb-text $(printf '%s\n' .text "${head[@]}" "${body[@]}" ${tail[@]+"${tail[@]}"} "$@" | b64)"
    printf '%s\n' 'data $counter = { w 30 }' 'export function w $main() {' '@start' '	%r =w call $__pathb_asm_t(w 10)' '	ret %r' '}'
  } > "$tmp/$f"
}
il plain.ssa
il listing.ssa "$odd"
ok=0 failed=0
check() {   # check NAME FILE none|cc [VAR=VALUE...] [-- ARG...]
  local name=$1 file=$2 want=$3 got ran=none vars=(PATHB_JIT_DEBUG=)
  shift 3
  while [ $# -gt 0 ] && [ "$1" != -- ]; do vars+=("$1"); shift; done
  [ $# -eq 0 ] || shift
  rm -f "$tmp/cc.log"
  env CC="$tmp/cc" "${vars[@]}" ${jitexec[@]+"${jitexec[@]}"} "$jit/pathb-jit" "$@" "$tmp/$file" 2> "$tmp/err"; got=$?
  [ -e "$tmp/cc.log" ] && ran=cc
  if [ $got = 42 ] && [ $ran = "$want" ]; then ok=$((ok+1)); else echo "FAIL $name: status $got, child process: $ran: $(head -1 "$tmp/err")"; failed=$((failed+1)); fi
}
mkdir "$tmp/cache"
check "in process" plain.ssa none
check "refused" listing.ssa cc
check "PATHB_JIT_AS=cc" plain.ssa cc PATHB_JIT_AS=cc
check "cache, empty" listing.ssa cc -- --cache "$tmp/cache"
check "cache, full" listing.ssa none -- --cache "$tmp/cache"
echo "pathb-jit asm: $ok passed, $failed failed"
[ $failed = 0 ]
