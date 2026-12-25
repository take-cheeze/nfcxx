#!/usr/bin/env bash
# The functions of tools/pathb-jit in gdb (its JIT interface; docs/notes/pathb-jit.md, "Debuggers"): backtraces name them and reach pathb-jit's
# main through them, compiled or from the cache; a breakpoint by name; inline asm, also with call frame information only; PATHB_JIT_GDB=0; and,
# of C++ code from nfcxx -g, a throw, a breakpoint by line, and the lines of a backtrace. Skipped where there is no gdb. The host's machine only.
#   tests/pathb-jit/gdb.sh
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root" || exit 2
unset PATHB_JIT_ARCH
. tests/pathb-jit/arch.sh
command -v gdb > /dev/null 2>&1 || { echo "pathb-jit gdb: skipped (no gdb)"; exit 0; }
d=$tmp pass=0 fail=0
printf 'export function w $leaf(l %%p) {\n@s\n\t%%v =w loadw %%p\n\tret %%v\n}\n' > "$d/leaf.ssa"   # reads address 0
printf 'export function w $middle(l %%p) {\n@s\n\t%%y =w call $leaf(l %%p)\n\t%%z =w add %%y, 1\n\tret %%z\n}\n' > "$d/middle.ssa"
printf 'export function w $main() {\n@s\n\t%%r =w call $middle(l 0)\n\t%%r =w add %%r, 1\n\tret %%r\n}\n' > "$d/main.ssa"
# inline asm helpers that read address 0: with a frame pointer, and with none, whose .cfi_* directives gdb needs
case $jitarch in
riscv64)
  frame=('	addi sp, sp, -16' '	sd ra, 8(sp)' '	sd s0, 0(sp)' '	addi s0, sp, 16' '	lw a0, 0(zero)' '	ld ra, 8(sp)' '	ld s0, 0(sp)' '	addi sp, sp, 16' '	ret')
  cfi=('	addi sp, sp, -48' '	.cfi_def_cfa_offset 48' '	sd s1, 40(sp)' '	.cfi_offset s1, -8' '	lw a0, 0(zero)' '	ld s1, 40(sp)' '	addi sp, sp, 48'
       '	.cfi_def_cfa_offset 0' '	ret') ;;
aarch64)
  frame=('	stp x29, x30, [sp, -16]!' '	mov x29, sp' '	mov x1, 0' '	ldr w0, [x1]' '	ldp x29, x30, [sp], 16' '	ret')
  cfi=('	sub sp, sp, 48' '	.cfi_def_cfa_offset 48' '	str x19, [sp, 40]' '	.cfi_offset x19, -8' '	mov x1, 0' '	ldr w0, [x1]' '	ldr x19, [sp, 40]'
       '	add sp, sp, 48' '	.cfi_def_cfa_offset 0' '	ret') ;;
*)
  frame=('	pushq %rbp' '	movq %rsp, %rbp' '	movl 0, %eax' '	popq %rbp' '	ret')
  cfi=('	pushq %rbx' '	.cfi_def_cfa_offset 16' '	.cfi_offset %rbx, -16' '	subq $32, %rsp' '	.cfi_def_cfa_offset 48' '	movl 0, %eax'
       '	addq $32, %rsp' '	.cfi_def_cfa_offset 16' '	popq %rbx' '	.cfi_def_cfa_offset 8' '	ret') ;;
esac
helper() {   # helper NAME LINES...: a unit whose main calls it
  local n=$1
  shift
  printf 'export function w $main() {\n@s\n\tcall $%s(l 0)\n\tret 0\n}\n# pathb-text %s\n' "$n" \
    "$(printf '%s\n' .text ".weak $n" ".type $n, %function" "$n:" "$@" ".size $n, .-$n" | base64 -w0)" > "$d/$n.ssa"
}
helper asm_frame "${frame[@]}"
helper asm_cfi '	.cfi_startproc' "${cfi[@]}" '	.cfi_endproc'

debug() {   # debug OUT GDB-COMMANDS... -- ARGS OF pathb-jit...
  local out=$1 cmds=()
  shift
  while [ "$1" != -- ]; do cmds+=(-ex "$1"); shift; done
  shift
  (cd "$d" && timeout 100 gdb -q -batch -nx -iex "set debuginfod enabled off" -ex "set breakpoint pending on" "${cmds[@]}" --args "$jit/pathb-jit" "$@") > "$d/$out" 2>&1
}
check() {   # check NAME OUT PATTERN...: the frames of the backtrace, in order
  local name=$1 out=$2 bt re="" p
  shift 2
  bt=$(grep '^#' "$d/$out")
  for p in "$@"; do re="$re${re:+.*}$p"; done
  if tr '\n' ' ' <<< "$bt" | grep -Eq "$re"; then pass=$((pass+1)); else echo "FAIL $name: want $*"; sed 's,^,     ,' <<< "$bt"; fail=$((fail+1)); fi
}
host='main \(.*main\.cpp' prog=(leaf.ssa middle.ssa main.ssa)
crash=("#0 .* in leaf \(\)" "#1 .* in middle \(\)" "#2 .* in main \(\)" "$host")
mkdir "$d/cache"
{ (cd "$d" && "$jit/pathb-jit" --cache cache "${prog[@]}"); } > /dev/null 2>&1
ls "$d"/cache/*.pjc > /dev/null 2>&1 || { echo "FAIL no cache file"; fail=1; }
debug crash run bt -- "${prog[@]}" &
debug cached run bt -- --cache cache "${prog[@]}" &
debug break "break middle" run bt -- "${prog[@]}" &
debug frame run bt -- asm_frame.ssa &
wait
debug cfi run bt -- asm_cfi.ssa &
PATHB_JIT_GDB=0 debug off run bt -- "${prog[@]}" &
wait
check "a crash" crash "${crash[@]}"
check "a crash, code from the cache" cached "${crash[@]}"
check "a breakpoint by name" break "#0 .* in middle \(\)" "#1 .* in main \(\)" "$host"
check "inline asm" frame "#0 .* in asm_frame \(\)" "#1 .* in main \(\)" "$host"
check "inline asm, .cfi only" cfi "#0 .* in asm_cfi \(\)" "#1 .* in main \(\)" "$host"
if grep -q 'in leaf ()' "$d/off"; then echo "FAIL PATHB_JIT_GDB=0"; fail=$((fail+1)); else pass=$((pass+1)); fi

if NFCXX_IR_LOC=1 PATHB_KEEP=$d NFCXX_PATH=b ./nfcxx -g -c tests/pathb-jit/cases/eh_frames.cpp -o "$d/native.o" > "$d/err" 2>&1 &&
   scripts/pathb-ssa-build --debug-lines --il="$d/eh.ssa" --il-only "$d/eh_frames.ir" >> "$d/err" 2>&1; then
  libs=(-l libstdc++.so.6 -l libatomic.so.1 -l "$jit/libnfcxxld.so")
  src='eh_frames\.cpp'
  debug throw "catch throw" run bt -- "${libs[@]}" eh.ssa &
  debug lines "break eh_frames.cpp:15" run bt -- "${libs[@]}" eh.ssa &
  wait
  # (the names of functions with lines are the symbols', as in an object of GNU as)
  check "a C++ throw" throw "__cxa_throw" "in _Z7throweri \(\)" "in _Z3midillllll \(\)" "in _Z5outeriPi \(\)" "in main \(\)" "$host"
  check "lines" lines "#0 .*_Z7throweri \(\) at .*$src:15" "#1 .* in _Z3midillllll \(\) at .*$src:21" "#2 .* in _Z5outeriPi \(\) at .*$src:28" \
    "#3 .* in main \(\) at .*$src:52" "$host"
else
  echo "FAIL nfcxx -g: $(head -1 "$d/err")"; fail=$((fail+1))
fi
echo "pathb-jit gdb: $pass passed, $fail failed"
[ $fail = 0 ]
