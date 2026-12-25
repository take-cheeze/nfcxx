#!/usr/bin/env bash
# qbemir's functions in gdb (GDB's JIT interface, tools/qbe-mir/qbemir-elf.c; docs/notes/qbe-mir.md, "Debuggers"): a
# program crashes in IL code under gdb, and the backtrace must name the IL functions and reach qbemir-run's main
# through them -- compiled lazily, eagerly, and loaded from the code cache; a breakpoint by name on a function not yet
# compiled must stop in it; an inline asm helper (`# pathb-text`, assembled and loaded in process) is named too, and
# gdb unwinds through one that has only call frame information (its .eh_frame);
# QBEMIR_GDB=0 must turn it off. With a Path B nfcxx, also a C++ throw (catch throw): its frames by their C++ names.
# The same for the sljit tier (--sljit): crashes in sljit code called from MIR's code and the reverse, a breakpoint by
# name on an sljit function and one on its tier-up stub ("NAME [entry]"), a function before and after its tier-up
# (QBEMIR_TIERUP=1: one breakpoint with a location in each version), and the C++ throw through sljit frames.
# Source lines (nfcxx -g, dbgloc): a breakpoint by file:line, and file:line in each frame, for MIR's and sljit's code.
# Skips (exit 0) when gdb is not installed. Needs scripts/setup-qbe-mir.sh.
# QBEMIR_ARCH (tests/qbe-mir/arch.sh): another target's qbemir-run runs under qemu's gdb stub (qemu-<arch> -g PORT),
# debugged by gdb-multiarch, "run" becoming "continue"; QBEMIR_GDB=1 there, since qemu hides the tracer from the process.
set -u
cd "$(dirname "$0")/../.."
root=$PWD
. tests/qbe-mir/arch.sh
run=$qmdir/qbemir-run
[ -x "$run" ] || { echo "qbe-mir: run scripts/setup-qbe-mir.sh first" >&2; exit 2; }
gdb=gdb
[ ${#qmexec[@]} -eq 0 ] || gdb=gdb-multiarch
command -v $gdb >/dev/null 2>&1 || { echo "qbe-mir gdb-jit: skipped (no $gdb)"; exit 0; }
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
pass=0 fail=0

# leaf, middle and main in three units, so that MIR inlines none of them; leaf reads address 0
cat > "$d/leaf.ssa" <<'EOF'
export function w $leaf(l %p) {
@s
	%v =w loadw %p
	ret %v
}
EOF
cat > "$d/middle.ssa" <<'EOF'
export function w $middle(l %p) {
@s
	%y =w call $leaf(l %p)
	%z =w add %y, 1
	ret %z
}
EOF
cat > "$d/main.ssa" <<'EOF'
export function w $main() {
@s
	%r =w call $middle(l 0)
	ret %r
}
EOF
# an inline asm helper as Path B writes one (scripts/pathb-ssa-qbe.rb), which reads address 0 too
case $qmarch in
riscv64) body=('	addi sp, sp, -16' '	sd ra, 8(sp)' '	sd s0, 0(sp)' '	addi s0, sp, 16' '	lw a0, 0(zero)'
               '	ld ra, 8(sp)' '	ld s0, 0(sp)' '	addi sp, sp, 16' '	ret') ;;
aarch64) body=('	stp x29, x30, [sp, -16]!' '	mov x29, sp' '	mov x1, 0' '	ldr w0, [x1]' '	ldp x29, x30, [sp], 16' '	ret') ;;
*) body=('	pushq %rbp' '	movq %rsp, %rbp' '	movl 0, %eax' '	popq %rbp' '	ret') ;;
esac
helper=$(printf '%s\n' '.text' '.weak __pathb_asm_gdbtest' '.type __pathb_asm_gdbtest, %function' \
  '__pathb_asm_gdbtest:' "${body[@]}" '.size __pathb_asm_gdbtest, .-__pathb_asm_gdbtest' | base64 -w0)
cat > "$d/asm.ssa" <<EOF
export function w \$main() {
@s
	call \$__pathb_asm_gdbtest(l 0)
	ret 0
}
# pathb-text $helper
EOF
# one with no frame pointer, only call frame information (.cfi_*): gdb unwinds it through its .eh_frame
case $qmarch in
riscv64) body=('	addi sp, sp, -48' '	.cfi_def_cfa_offset 48' '	sd s1, 40(sp)' '	.cfi_offset s1, -8' '	lw a0, 0(zero)'
               '	ld s1, 40(sp)' '	addi sp, sp, 48' '	.cfi_def_cfa_offset 0' '	ret') ;;
aarch64) body=('	sub sp, sp, 48' '	.cfi_def_cfa_offset 48' '	str x19, [sp, 40]' '	.cfi_offset x19, -8' '	mov x1, 0'
               '	ldr w0, [x1]' '	ldr x19, [sp, 40]' '	add sp, sp, 48' '	.cfi_def_cfa_offset 0' '	ret') ;;
*) body=('	pushq %rbx' '	.cfi_def_cfa_offset 16' '	.cfi_offset %rbx, -16' '	subq $32, %rsp' '	.cfi_def_cfa_offset 48'
         '	movl 0, %eax' '	addq $32, %rsp' '	.cfi_def_cfa_offset 16' '	popq %rbx' '	.cfi_def_cfa_offset 8' '	ret') ;;
esac
cfihelper=$(printf '%s\n' '.text' '.weak __pathb_asm_gdbcfi' '.type __pathb_asm_gdbcfi, %function' \
  '__pathb_asm_gdbcfi:' '	.cfi_startproc' "${body[@]}" '	.cfi_endproc' \
  '.size __pathb_asm_gdbcfi, .-__pathb_asm_gdbcfi' | base64 -w0)
cat > "$d/asmcfi.ssa" <<EOF
export function w \$cfimid() {
@s
	call \$__pathb_asm_gdbcfi(l 0)
	ret 0
}
# pathb-text $cfihelper
EOF
cat > "$d/cfimain.ssa" <<EOF
export function w \$main() {
@s
	%r =w call \$cfimid()
	ret %r
}
EOF

# the sljit tier: mirmid and mirleaf are MIR's (QBEMIR_SLJIT_MIR names them), the others sljit's
cat > "$d/slmir.ssa" <<'EOF'
export function w $slleaf(l %p) {
@s
	%v =w loadw %p
	ret %v
}
export function w $mirmid(l %p, l %n) {
@s
	%b =l alloc8 %n
	storel %p, %b
	%q =l loadl %b
	%y =w call $slleaf(l %q)
	%z =w add %y, 1
	ret %z
}
export function w $main() {
@s
	%r =w call $mirmid(l 0, l 8)
	ret %r
}
EOF
cat > "$d/mirsl.ssa" <<'EOF'
export function w $mirleaf(l %p, l %n) {
@s
	%b =l alloc8 %n
	storel %p, %b
	%q =l loadl %b
	%v =w loadw %q
	ret %v
}
export function w $slmid(l %p) {
@s
	%y =w call $mirleaf(l %p, l 8)
	%z =w add %y, 1
	ret %z
}
export function w $main() {
@s
	%r =w call $slmid(l 0)
	ret %r
}
EOF
# tleaf is called twice: at QBEMIR_TIERUP=1 the first call (sljit's code) tiers it, the second runs MIR's and crashes
cat > "$d/tier.ssa" <<'EOF'
export function w $tleaf(l %p) {
@s
	%v =w loadw %p
	ret %v
}
export function w $main() {
@s
	%a =l alloc4 4
	storew 41, %a
	%x =w call $tleaf(l %a)
	%y =w call $tleaf(l 0)
	%r =w add %x, %y
	ret %r
}
EOF

gdbrun() {   # gdbrun OUT GDB-COMMANDS... -- QBEMIR-RUN-ARGS...
  local out=$1; shift
  local cmds=()
  while [ "$1" != -- ]; do cmds+=(-ex "$1"); shift; done
  shift
  if [ ${#qmexec[@]} -eq 0 ]; then
    (cd "$d" && timeout 120 gdb -q -batch -nx -ex "set breakpoint pending on" "${cmds[@]}" --args "$run" "$@") >"$out" 2>&1
    return
  fi
  local port=$((20000 + RANDOM % 20000)) c=() x
  for x in "${cmds[@]}"; do [ "$x" = run ] && x=continue; c+=("$x"); done
  (cd "$d" && { QBEMIR_GDB=${QBEMIR_GDB-1} timeout 120 ${qmexec[@]+"${qmexec[@]}"} -g "$port" "$run" "$@" & sleep 1
    timeout 120 gdb-multiarch -q -batch -nx -ex "set sysroot $QEMU_LD_PREFIX" -ex "file $run" \
      -ex "target remote :$port" -ex "set breakpoint pending on" "${c[@]}"; wait; }) >"$out" 2>&1
}

check() {   # check NAME OUT PATTERN... (each an extended regexp, in order, one per backtrace line)
  local name=$1 out=$2; shift 2
  local bt; bt=$(grep '^#' "$out")
  local re=""
  for p in "$@"; do re="$re${re:+.*}$p"; done
  if tr '\n' ' ' <<<"$bt" | grep -Eq "$re"; then echo "ok   $name"; pass=$((pass+1))
  else echo "FAIL $name: want $*"; sed 's,^,     ,' <<<"$bt"; fail=$((fail+1)); fi
}

crash=("#[0-9]+ .* in leaf \(\)" "#[0-9]+ .* in middle \(\)" "#[0-9]+ .* in main \(\)" "#[0-9]+ .* main \(.*qbemir-run\.c")
gdbrun "$d/lazy" run bt -- leaf.ssa middle.ssa main.ssa
check "crash, lazily compiled" "$d/lazy" "${crash[@]}"
gdbrun "$d/eager" run bt -- --eager leaf.ssa middle.ssa main.ssa
check "crash, compiled at link" "$d/eager" "${crash[@]}"
mkdir -p "$d/cache"
( (cd "$d" && ${qmexec[@]+"${qmexec[@]}"} "$run" --eager --cache cache leaf.ssa middle.ssa main.ssa) ) >/dev/null 2>&1   # fills the cache, crashes
gdbrun "$d/cached" run bt -- --cache cache leaf.ssa middle.ssa main.ssa
if ls "$d/cache"/*.qmc >/dev/null 2>&1; then check "crash, from the code cache" "$d/cached" "${crash[@]}"
else echo "FAIL crash, from the code cache: no cache file"; fail=$((fail+1)); fi
gdbrun "$d/break" "break middle" run bt -- leaf.ssa middle.ssa main.ssa
check "breakpoint by name" "$d/break" "#0 .* in middle \(\)" "#1 .* in main \(\)" "#2 .* main \(.*qbemir-run\.c"
gdbrun "$d/asm" run bt -- asm.ssa
check "inline asm helper" "$d/asm" "#0 .* in __pathb_asm_gdbtest \(\)" "#1 .* in main \(\)" "#2 .* main \(.*qbemir-run\.c"
gdbrun "$d/asmcfi" run bt -- asmcfi.ssa cfimain.ssa
check "inline asm helper, .cfi only" "$d/asmcfi" "#0 .* in __pathb_asm_gdbcfi \(\)" "#1 .* in cfimid \(\)" "#2 .* in main \(\)" \
  "#3 .* main \(.*qbemir-run\.c"
QBEMIR_GDB=0 gdbrun "$d/off" run bt -- leaf.ssa middle.ssa main.ssa
if grep -q 'in leaf ()' "$d/off"; then echo "FAIL QBEMIR_GDB=0 still registers"; fail=$((fail+1))
else echo "ok   QBEMIR_GDB=0"; pass=$((pass+1)); fi

# the sljit tier (QBEMIR_SLJIT_DEBUG says which functions are sljit's)
sl() {   # sl NAME OUT FUNCTION...: each FUNCTION was sljit's in the run
  local name=$1 out=$2 f; shift 2
  for f in "$@"; do
    grep -q "qbemir sljit: \\\$$f: [0-9]* bytes" "$out" || { echo "FAIL $name: \$$f is not sljit's"; fail=$((fail+1)); return 1; }
  done
}
mir() {   # mir NAME OUT FUNCTION...: each FUNCTION was MIR's in the run
  local name=$1 out=$2 f; shift 2
  for f in "$@"; do
    grep -q "qbemir sljit: \\\$$f: MIR's" "$out" || { echo "FAIL $name: \$$f is not MIR's"; fail=$((fail+1)); return 1; }
  done
}
QBEMIR_SLJIT_MIR=mirmid,mirleaf QBEMIR_SLJIT_DEBUG=1 gdbrun "$d/sl1" run bt -- --sljit slmir.ssa
sl "sljit called from MIR" "$d/sl1" slleaf main && mir "sljit called from MIR" "$d/sl1" mirmid && \
  check "crash in sljit code called from MIR's" "$d/sl1" "#0 .* in slleaf \(\)" "#1 .* in mirmid \(\)" "#2 .* in main \(\)" \
    "main \(.*qbemir-run\.c"
QBEMIR_SLJIT_MIR=mirmid,mirleaf QBEMIR_SLJIT_DEBUG=1 gdbrun "$d/sl2" run bt -- --sljit --eager mirsl.ssa
sl "MIR called from sljit" "$d/sl2" slmid main && mir "MIR called from sljit" "$d/sl2" mirleaf && \
  check "crash in MIR's code called from sljit's" "$d/sl2" "#0 .* in mirleaf \(\)" "#1 .* in slmid \(\)" "#2 .* in main \(\)" \
    "main \(.*qbemir-run\.c"
QBEMIR_SLJIT_DEBUG=1 gdbrun "$d/sl3" "break middle" run bt -- --sljit leaf.ssa middle.ssa main.ssa
sl "sljit breakpoint" "$d/sl3" leaf middle main && \
  check "breakpoint by name, sljit" "$d/sl3" "#0 .* in middle \(\)" "#1 .* in main \(\)" "#2 .* main \(.*qbemir-run\.c"
# (sljit's callers jump through the stub's target word, so the stub runs for calls from the host and MIR)
QBEMIR_SLJIT_MIR=mirmid,mirleaf gdbrun "$d/sl4" "break 'main [entry]'" run bt -- --sljit mirsl.ssa
check "breakpoint on a tier-up stub" "$d/sl4" "#0 .* in main \[entry\] \(\)" "#1 .* main \(.*qbemir-run\.c"
QBEMIR_TIERUP=1 gdbrun "$d/sl5" "break tleaf" run bt continue bt continue bt "info breakpoints" -- --sljit tier.ssa
# (riscv64: GDB's prologue analysis takes the load of MIR's tleaf, its first instruction, for prologue and puts the
# breakpoint after it, so the second call stops at the crash, in MIR's version: one stop fewer)
again=("#0 .* in tleaf \(\)" "#1 .* in main \(\)")
[ "$qmarch" = riscv64 ] && again=()
if grep -Eq '^1\.2 ' "$d/sl5"; then
  check "before and after tier-up" "$d/sl5" "#0 .* in tleaf \(\)" "#1 .* in main \(\)" "${again[@]}" \
    "#0 .* in tleaf \(\)" "#1 .* in main \(\)" "#2 .* main \(.*qbemir-run\.c"
else echo "FAIL before and after tier-up: no location of the breakpoint in each version"; sed 's,^,     ,' "$d/sl5"; fail=$((fail+1)); fi
QBEMIR_GDB=0 gdbrun "$d/sloff" run bt -- --sljit leaf.ssa middle.ssa main.ssa
if grep -q 'in leaf ()' "$d/sloff"; then echo "FAIL QBEMIR_GDB=0 still registers sljit's code"; fail=$((fail+1))
else echo "ok   QBEMIR_GDB=0, sljit"; pass=$((pass+1)); fi

# C++ through Path B: a throw from IL code, stopped at __cxa_throw
if env "${qmpb[@]:0:4}" PATHB_KEEP="$d" NFCXX_PATH=b ./nfcxx tests/qbe-mir/cases/eh_frames.cpp -o "$d/native" >"$d/err" 2>&1 \
   && env "${qmpb[@]}" scripts/pathb-ssa-build --il="$d/eh_frames.ssa" ${qmil[@]+"${qmil[@]}"} -o /dev/null "$d/eh_frames.ir" >>"$d/err" 2>&1; then
  throw=("__cxa_throw" "in thrower\(int\) \(\)" "in mid\(int, long" "in outer\(int, int\*\) \(\)" "in main \(\)"
    "main \(.*qbemir-run\.c")
  libs=(-l libstdc++.so.6 -l libatomic.so.1 -l "$qmdir/libnfcxxld.so")
  gdbrun "$d/throw" "catch throw" run bt -- "${libs[@]}" eh_frames.ssa
  check "C++ throw" "$d/throw" "${throw[@]}"
  QBEMIR_SLJIT_DEBUG=1 gdbrun "$d/slthrow" "catch throw" run bt -- --sljit "${libs[@]}" eh_frames.ssa
  sl "C++ throw, sljit" "$d/slthrow" _Z7throweri _Z3midillllll _Z5outeriPi main && \
    check "C++ throw through sljit frames" "$d/slthrow" "${throw[@]}"
else
  echo "skip C++ throw (no Path B nfcxx: $(head -1 "$d/err"))"
fi
# source lines (dbgloc, from nfcxx -g with NFCXX_IR_LOC=1): a breakpoint by file:line on a function not compiled yet,
# and each frame of the backtrace at its line -- MIR's code lazily and eagerly, and sljit's
if NFCXX_IR_LOC=1 PATHB_KEEP=$d/g NFCXX_PATH=b ./nfcxx -g tests/qbe-mir/cases/eh_frames.cpp -o "$d/gnative" >"$d/gerr" 2>&1 \
   && scripts/pathb-ssa-build --debug-lines --il="$d/eh_lines.ssa" -o /dev/null "$d/g/eh_frames.ir" >>"$d/gerr" 2>&1; then
  src="eh_frames\\.cpp"
  lines=("#0 .*thrower\\(int\\) \\(\\) at .*$src:15" "#1 .* in mid\\(int, long.* at .*$src:21"
    "#2 .* in outer\\(int, int\\*\\) \\(\\) at .*$src:28" "#3 .* in main \\(\\) at .*$src:52" "main \\(.*qbemir-run\\.c")
  libs=(-l libstdc++.so.6 -l libatomic.so.1 -l "$qmdir/libnfcxxld.so")
  gdbrun "$d/lines" "break eh_frames.cpp:15" run bt -- "${libs[@]}" eh_lines.ssa
  check "breakpoint by line, backtrace with lines" "$d/lines" "${lines[@]}"
  gdbrun "$d/lines2" "break eh_frames.cpp:15" run bt -- --eager "${libs[@]}" eh_lines.ssa
  check "lines, compiled at link" "$d/lines2" "${lines[@]}"
  QBEMIR_SLJIT_DEBUG=1 gdbrun "$d/sllines" "break eh_frames.cpp:15" run bt -- --sljit "${libs[@]}" eh_lines.ssa
  sl "lines, sljit" "$d/sllines" _Z7throweri _Z3midillllll _Z5outeriPi main && \
    check "lines, sljit" "$d/sllines" "${lines[@]}"
else
  echo "skip source lines (no Path B nfcxx -g: $(head -1 "$d/gerr"))"
fi
echo "qbe-mir gdb-jit: $pass ok, $fail failed"
[ "$fail" -eq 0 ]
