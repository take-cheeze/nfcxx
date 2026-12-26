#!/usr/bin/env bash
# Path B stage 3: translation validation of the IR -> QBE emitter (scripts/pathb-qbe-emit.rb, run by scripts/mrb.rb: its native build or CRuby).
#
# For each program: scripts/pathb-dump.rb --ir (the harness) -> scripts/pathb-qbe-emit.rb -> tools/pathb-cg ->
# cc -c -> link with EDG's runtime the way eccp links (-L build/edg/lib -lC -lstdc++ -lgcc_s -lpthread -lm -latomic; libC.a first, so EDG's EH runtime and operator new/delete win) -> run.
# The exit code must equal the // EXPECT: value. The gcc backend (NFCXX_BACKEND=gcc ./nfcxx) must agree with it.
#
#   tests/pathb-qbe/cases/*.cpp   probes of the emitted subset: arithmetic, conversions, globals, control flow,
#                                 `continue`, bool loads, unreachable code. A probe with a `// GCC: undefined` line
#                                 relies on a case C++ leaves undefined: only EXPECT is checked, gcc is not compared.
#                                 `// GCC-SKIP-AARCH64: reason` is the same only on hosts with `uname -m` = aarch64 (Linux arm64).
#                                 A probe with a `// GCC-SKIP: reason` line uses something the host gcc lacks (its reason is
#                                 printed): only EXPECT is checked, gcc is not compared.
#                                 volatile.cpp and tls.cpp: volatile accesses and thread-local objects (a second pthread).
#                                 A probe with a `// IR-OPT: FLAGS` line runs scripts/pathb-ir-opt.rb FLAGS on its IR before the
#                                 emitter (pure_call_*.cpp: --hoist-pure), so the emitted code of the passes is checked too.
#                                 A probe may carry `// ASM-COUNT: FUNCTION PREFIX N` lines: the assembly of FUNCTION must
#                                 call exactly N functions whose name starts with PREFIX (check_asm below);
#                                 `// ASM-ORDER: FUNCTION FIRST SECOND` lines: a call of FIRST* comes before one of SECOND*.
#                                 A probe with a `// STDOUT: same` line also needs the same standard output as the gcc
#                                 backend (dyn_*.cpp: constructor/destructor order of global, static and heap objects).
#                                 eh_*.cpp: C++ exceptions through EDG's setjmp/longjmp ABI and the runtime in libC.a
#                                 (docs/notes/pathb-stage3.md, "C++ exceptions"). `// STD: c++14` selects the standard.
#   tests/cases/*.cpp             the regression programs (same EXPECT values as the production runner).
#   tests/pathb-qbe/multi/*/      programs of several translation units (all *.cpp of a directory, linked together):
#                                 COMDAT/weak linkage of inline and template code from a shared header.
#   tests/pathb-qbe/traps/*.cpp   programs whose checked operations must abort (exit status 134, SIGABRT); a
#                                 `// TRAP-STDERR: text` line also requires that text on stderr (EH runtime messages).
#                                 Built with NFCXX_IR_OVERFLOW=trap. The gcc backend is not compared: C leaves
#                                 these cases undefined (gcc dies with SIGFPE or SIGSEGV instead).
#                                 `// TRAP-SANITIZE: undefined` builds with the sanitizer instead (a `// SANITIZE:` line does the
#                                 same for a probe in cases/ that must run clean and agree with gcc; docs/notes/ubsan.md).
#                                 `// TRAP-EXIT: 132` expects another signal (128 + 4, SIGILL: __builtin_trap, asm ud2);
#                                 `// TRAP-EXIT-AARCH64: 133` replaces it on Linux aarch64 only (SIGTRAP: brk);
#                                 `// TRAP-SKIP-AARCH64: reason` on Linux aarch64: no trap expected there (the host does not trap);
#                                 the program must exit as the gcc backend's build does on that host (counted as n/a);
#                                 `// TRAP-IR: default` builds without NFCXX_IR_OVERFLOW=trap (VLA lowering contains a
#                                 checked 64-bit signed multiply, which trap mode refuses).
#
# A node, type or marker the emitter does not handle is REFUSED: reported with its reason, not counted as a
# failure. Any other problem (front end, emitter error, QBE, assembler, linker, wrong exit code, gcc disagreeing
# with EXPECT) is a failure, and the script exits 1. Needs the stage 3 harness: PATHB_CPFE and PATHB_BASE must
# point at a build made by scripts/setup-pathb.sh (see docs/notes/pathb-stage3.md). Exit 2 when the harness or
# the code generator is missing.
# The C++ and atomic libraries of the host (macOS has libc++ and no libstdc++, libgcc_s or libatomic).
if [ "$(uname -s)" = Darwin ]; then cxx_link_libs="-lc++"; atomic_link_lib=""; else cxx_link_libs="-lstdc++ -lgcc_s"; atomic_link_lib="-latomic"; fi
# Run-time limit for a test program: timeout(1) where the host has it (macOS does not ship it).
tmo="timeout 10 "; command -v timeout >/dev/null 2>&1 || tmo=""
cd "$(dirname "$0")/../.."
root=$PWD
cpfe=${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}
[ -x "$cpfe" ] || { echo "pathb-qbe: no harness at $cpfe; set PATHB_CPFE and PATHB_BASE (docs/notes/pathb-stage3.md)" >&2; exit 2; }
qbe=${QBE:-$(ruby scripts/pathb-cg.rb)}   # (tools/pathb-cg, or a QBE)
# The QBE target: PATHB_QBE_TARGET (passed to QBE with -t), else the host's, which is QBE's default. The append step takes
# the arm64 or x86-64 helpers and the Apple or ELF forms from it (scripts/pathb-qbe-emit.rb, asm_helper).
host_qbe_target() { ruby "$root/scripts/host-sys.rb" host_qbe_target; }
qbe_t=(); [ -n "${PATHB_QBE_TARGET:-}" ] && qbe_t=(-t "$PATHB_QBE_TARGET")
qbe_target=${PATHB_QBE_TARGET:-$(host_qbe_target)}
[ -x "$qbe" ] || { echo "pathb-qbe: no code generator (QBE, or scripts/pathb-cg.rb)" >&2; exit 2; }
libdir=${EDG_LIB:-$root/build/edg/lib}
# The EH shim (lib/ehshim; exceptions thrown by libstdc++.so, std::exception_ptr) is part of every hosted program the
# driver links, so it is part of every program linked here. Empty when it cannot be built (NFCXX_EHSHIM=0 too), and with a
# harness that has exception tables (eh-tables beside its cpfe): those programs use libstdc++'s EH runtime, which
# scripts/pathb-ldrt.rb's link script puts ahead of libC.a (docs/notes/pathb-zero-cost-eh.md).
eh_tables=0; [ -f "$(dirname "$cpfe")/eh-tables" ] && eh_tables=1
shim=; [ $eh_tables = 1 ] || shim=$(scripts/ehshim.rb) || shim=
export PATHB_CPFE=$cpfe
export PATHB_BASE=${PATHB_BASE:-$root/build/pathb/edg-base}
emit=scripts/pathb-qbe-emit.rb
# This emitter does not read the thunks of AArch64's long double convention: a program that needs them is refused here. The driver's
# SSA route has it (tests/cxx-driver/run.sh, 21).
export NFCXX_LONG_DOUBLE_ABI=off
# Darwin: extern data through the GOT (pathb-cc does the same; pathb-qbe-emit.rb, --extern-data-got).
emit_opts=(); { [ "$(uname -s)" = Darwin ] || [ "$(uname -m)" = aarch64 ] || [ "$(uname -m)" = arm64 ]; } && emit_opts=(--extern-data-got)
# arm64: the AAPCS64 even-register rule for 16-byte aligned aggregates is applied by the emitter (pathb-qbe-emit.rb, even_pad?)
case $(uname -s)/$(uname -m) in
  Linux/aarch64) emit_opts+=(--arm64-abi) ;;
  Darwin/arm64) emit_opts+=(--arm64-abi --arm64-abi-apple) ;;   # Apple: a variadic aggregate is on the stack
esac
mrb=$root/scripts/mrb.rb
ldrt=$(scripts/pathb-ldrt.rb) || exit 2   # the long double helpers (be/nfcxx_ldrt.c, docs/notes/pathb-longdouble.md)

tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
total=0; built=0; ran=0; match=0; refused=0; failed=0; trapped=0; na=0
lines=()

expect_of() { sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "$1" | head -1; }
# `// STD: c++14` in a probe selects the language standard (default c++23), for pathb-dump and for the gcc backend.
# C++ exceptions: dynamic exception specifications exist only before C++17.
std_of() { sed -n 's,^// STD: *\(c++[0-9]*\).*,-std=\1,p' "$1" | head -1; }
# `// NFCXX-FLAGS: --gnu-version=140000` (bit_generic: GCC 14 builtins) is passed on to pathb-dump, as nfcxx gets it,
# and to the gcc backend build compared with it (tests/cases/reflection_members.cpp: -std=c++26 -freflection).
flags_of() { sed -n 's,^// NFCXX-FLAGS: *,,p' "$1" | head -1; }

# check_asm <source> <asm>: the "// ASM-COUNT: FUNCTION PREFIX N" lines of a probe. The assembly of FUNCTION must
# contain exactly N call instructions whose callee starts with PREFIX (a tail call, a jmp to it, counts as a call). Volatile accesses are calls of helper
# functions (docs/notes/pathb-stage3.md), so this shows that QBE kept every one of them (and, with N = 0 on the same
# code without volatile, that the count means something). Prints the reason and fails when a count is wrong.
check_asm() {
  local src=$1 asm=$2 fnname prefix want got u=""
  # Apple's symbols have a leading underscore; an arm64 call is bl (a branch b), an x86-64 one callq or jmp.
  case $qbe_target in *_apple) u=_ ;; esac
  while read -r fnname prefix want; do
    got=$(awk -v f="$u$fnname" -v p="$prefix" -v u="$u" '
      $0 == f ":" { on = 1; next }
      on && (/^\.size / || (u != "" && /^_[^\t]*:$/)) { on = 0 }
      on && ($1 == "callq" || $1 == "jmp" || $1 == "bl" || $1 == "b") && (index($2, p) == 1 || (u != "" && index($2, u p) == 1)) { n++ }
      END { print n + 0 }' "$asm")
    if [ "$got" != "$want" ]; then echo "asm check: $fnname has $got calls to $prefix*, expected $want"; return 1; fi
  done < <(sed -n 's,^// ASM-COUNT: *\([A-Za-z_0-9]*\) \([A-Za-z_0-9]*\) \([0-9]*\).*,\1 \2 \3,p' "$src")
  # `// ASM-ORDER: FUNCTION FIRST SECOND`: in the assembly of FUNCTION the first call of a function starting with FIRST comes
  # before the first call of one starting with SECOND (the layout that [[likely]] and [[unlikely]] ask for).
  while read -r fnname prefix want; do
    got=$(awk -v f="$u$fnname" -v a="$prefix" -v b="$want" -v u="$u" '
      $0 == f ":" { on = 1; next }
      on && (/^\.size / || (u != "" && /^_[^\t]*:$/)) { on = 0 }
      on && ($1 == "callq" || $1 == "jmp" || $1 == "bl" || $1 == "b") && (index($2, a) == 1 || (u != "" && index($2, u a) == 1)) && !pa { pa = NR }
      on && ($1 == "callq" || $1 == "jmp" || $1 == "bl" || $1 == "b") && (index($2, b) == 1 || (u != "" && index($2, u b) == 1)) && !pb { pb = NR }
      END { print (pa && pb && pa < pb) ? "ok" : "no" }' "$asm")
    if [ "$got" != ok ]; then echo "asm check: in $fnname, a call of $prefix* does not come before a call of $want*"; return 1; fi
  done < <(sed -n 's,^// ASM-ORDER: *\([A-Za-z_0-9]*\) \([A-Za-z_0-9]*\) \([A-Za-z_0-9]*\).*,\1 \2 \3,p' "$src")
  return 0
}

# run_one <file> <mode: exit|trap>. Prints one table line and updates the counters.
run_one() {
  local f=$1 mode=$2 n name ir ssa s obj exe want got gcc_rc rc msg std flags
  std=$(std_of "$f"); flags=$(flags_of "$f")
  total=$((total + 1))
  n=${f#tests/}; n=${n//\//_}; n=${n%.cpp}; name=${f#tests/}
  ir=$tmp/$n.ir; ssa=$tmp/$n.ssa; s=$tmp/$n.s; obj=$tmp/$n.o; exe=$tmp/$n.exe
  # `// SANITIZE: undefined` (or `// TRAP-SANITIZE:` in traps/) builds as `nfcxx -fsanitize=` does (NFCXX_IR_SANITIZE,
  # docs/notes/ubsan.md): signed overflow is checked and a failing check reports its place on stderr before it aborts.
  san=$(sed -n 's#^// \(TRAP-\)\{0,1\}SANITIZE: *\([a-z,-]*\).*#\2#p' "$f" | head -1)
  if [ -n "$san" ]; then
    NFCXX_IR_SANITIZE=$san scripts/pathb-dump.rb --ir $std $flags "$f" > "$ir" 2> "$tmp/$n.fe" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: front end: $(head -1 "$tmp/$n.fe")"); return; }
  elif [ "$mode" = trap ] && ! grep -q '^// TRAP-IR: default' "$f"; then
    # (`// TRAP-IR: default` keeps the wrapping arithmetic: a checked 64-bit signed multiply, which the lowering of a
    # variable-length array contains, is refused in trap mode.)
    NFCXX_IR_OVERFLOW=trap scripts/pathb-dump.rb --ir $std $flags "$f" > "$ir" 2> "$tmp/$n.fe" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: front end: $(head -1 "$tmp/$n.fe")"); return; }
  else
    scripts/pathb-dump.rb --ir $std $flags "$f" > "$ir" 2> "$tmp/$n.fe" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: front end: $(head -1 "$tmp/$n.fe")"); return; }
  fi
  # `// IR-OPT: FLAGS` runs the IR passes (scripts/pathb-ir-opt.rb FLAGS) on the IR before the emitter, so the probe checks
  # their output against the gcc backend (pure_call_*.cpp: --hoist-pure).
  ir_opt=$(sed -n 's,^// IR-OPT: *,,p' "$f" | head -1)
  if [ -n "$ir_opt" ]; then
    ruby scripts/pathb-ir-opt.rb $ir_opt "$ir" > "$ir.opt" 2> "$tmp/$n.opt" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: IR passes: $(head -1 "$tmp/$n.opt")"); return; }
    mv "$ir.opt" "$ir"
  fi
  "$mrb" "$emit" ${emit_opts[@]+"${emit_opts[@]}"} "$ir" > "$ssa" 2> "$tmp/$n.emit" ; rc=$?
  if [ $rc = 3 ]; then
    refused=$((refused + 1)); lines+=("REFUSED  $name: $(head -1 "$tmp/$n.emit")"); return
  fi
  if [ $rc != 0 ]; then
    failed=$((failed + 1)); lines+=("FAIL     $name: emitter: $(head -1 "$tmp/$n.emit")"); return
  fi
  if ! "$qbe" ${qbe_t[@]+"${qbe_t[@]}"} "$ssa" > "$s" 2> "$tmp/$n.qbe"; then
    failed=$((failed + 1)); lines+=("FAIL     $name: $(basename "$qbe") rejected the emitted IL: $(head -1 "$tmp/$n.qbe")"); return
  fi
  # QBE has no weak linkage: .weak for the IR's (weak) definitions. Status 3: the target's assembler has no form for something
  # in the unit (an ifunc or file-scope asm on Apple), a refusal as an emitter refusal is.
  "$mrb" "$emit" --append-weak "$ssa" "$s" "$qbe_target" 2> "$tmp/$n.aw"; rc=$?
  if [ $rc = 3 ]; then refused=$((refused + 1)); lines+=("REFUSED  $name: $(head -1 "$tmp/$n.aw")"); return; fi
  if [ $rc != 0 ]; then failed=$((failed + 1)); lines+=("FAIL     $name: append-weak: $(head -1 "$tmp/$n.aw")"); return; fi
  if ! check_asm "$f" "$s" > "$tmp/$n.asmcheck"; then
    failed=$((failed + 1)); lines+=("FAIL     $name: $(head -1 "$tmp/$n.asmcheck")"); return
  fi
  if ! cc -c -o "$obj" "$s" 2> "$tmp/$n.as"; then
    failed=$((failed + 1)); lines+=("FAIL     $name: assembler: $(head -1 "$tmp/$n.as")"); return
  fi
  # Apple's ld64 cannot link a weak reference to a symbol nothing defines (the ELF link gives it address 0): on Darwin such a
  # reference is bound at load time instead (dynamic lookup: an absent symbol reads as null, as on ELF).
  wl=; if [ "$(uname -s)" = Darwin ] && grep -q '^[[:space:]]*\.weak_reference ' "$s"; then wl="-Wl,-undefined,dynamic_lookup"; fi
  if ! cc -o "$exe" "$obj" $wl "$ldrt" $shim "$libdir/libC.a" $cxx_link_libs -lpthread -lm $atomic_link_lib 2> "$tmp/$n.ld"; then
    failed=$((failed + 1)); lines+=("FAIL     $name: link: $(grep -m1 -o "undefined reference to .*" "$tmp/$n.ld" || head -1 "$tmp/$n.ld")"); return
  fi
  built=$((built + 1))
  sh -c "${tmo}"'"$0" > "$1" 2> "$2"; exit $?' "$exe" "$tmp/$n.stdout" "$tmp/$n.rt"; got=$?
  ran=$((ran + 1))
  if [ "$mode" = trap ]; then
    # `// TRAP-SKIP-AARCH64: reason` on Linux aarch64: the trap is not what this host does (the reason says why). The
    # program must then exit as the gcc backend's build of it does on this host (checked here, not assumed): the
    # trap expectation is not applied.
    skipa=$(sed -n 's,^// TRAP-SKIP-AARCH64: *,,p' "$f" | head -1)
    if [ -n "$skipa" ] && [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = aarch64 ]; then
      gcc_rc=compile-error
      if NFCXX_BACKEND=gcc ./nfcxx $std $flags "$f" -o "$tmp/$n.gcc" > /dev/null 2> "$tmp/$n.gccerr"; then
        sh -c "${tmo}"'"$0" > /dev/null 2>&1; exit $?' "$tmp/$n.gcc"; gcc_rc=$?
      fi
      if [ "$got" = "$gcc_rc" ]; then na=$((na + 1)); lines+=("n/a      $name: exit $got on aarch64, as the gcc backend ($skipa)")
      else failed=$((failed + 1)); lines+=("FAIL     $name: aarch64 exit $got, gcc backend $gcc_rc ($skipa)"); fi
      return
    fi
    # A `// TRAP-STDERR: text` line names a message the abort must have printed, so that a program which aborts for
    # another reason (a broken unwinder, say) is not taken for the trap it is testing.
    want=$(sed -n 's,^// TRAP-STDERR: *\(.*\),\1,p' "$f" | head -1)
    # With exception tables (eh_tables) std::terminate is libstdc++'s, whose message is "terminate called ..." where EDG's
    # runtime prints "terminate() called".
    [ $eh_tables = 1 ] && [ "$want" = "terminate() called" ] && want="terminate called"
    # `// TRAP-EXIT: 132` names another fatal signal (128 + signal): __builtin_trap and ud2 are SIGILL, not SIGABRT.
    wsig=$(sed -n 's,^// TRAP-EXIT: *\([0-9][0-9]*\).*,\1,p' "$f" | head -1); wsig=${wsig:-134}
    # `// TRAP-EXIT-AARCH64: 133` replaces TRAP-EXIT on Linux aarch64 only: there an illegal instruction (ud2, __builtin_trap)
    # is reported as SIGTRAP (brk), not SIGILL. The x86-64 expectation is unchanged.
    if [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = aarch64 ]; then
      wa=$(sed -n 's,^// TRAP-EXIT-AARCH64: *\([0-9][0-9]*\).*,\1,p' "$f" | head -1)
      [ -n "$wa" ] && wsig=$wa
    fi
    case $wsig in 134) sname=SIGABRT ;; 132) sname=SIGILL ;; 133) sname=SIGTRAP ;; *) sname="signal $((wsig - 128))" ;; esac
    if [ $got != $wsig ]; then failed=$((failed + 1)); lines+=("FAIL     $name: exit $got, expected a trap ($wsig)")
    elif [ -n "$want" ] && ! grep -qF "$want" "$tmp/$n.rt"; then
      failed=$((failed + 1)); lines+=("FAIL     $name: aborted, but stderr lacks '$want'")
    else trapped=$((trapped + 1)); lines+=("trapped  $name ($sname)"); fi
    return
  fi
  want=$(expect_of "$f")
  if [ -z "$want" ]; then failed=$((failed + 1)); lines+=("FAIL     $name: no // EXPECT: line"); return; fi
  gcc_rc=n/a
  skip=$(sed -n 's,^// GCC-SKIP: *,,p' "$f" | head -1)
  # `// PATHB-ONLY: reason` (tests/run.sh): the gcc backend's front end cannot compile it, or gives something else
  [ -n "$skip" ] || skip=$(sed -n 's,^// PATHB-ONLY: *,,p' "$f" | head -1)
  # `// GCC-SKIP-AARCH64: reason` is the same on aarch64 only (the x86-64 comparison is kept)
  if [ -z "$skip" ] && [ "$(uname -m)" = aarch64 ]; then skip=$(sed -n 's,^// GCC-SKIP-AARCH64: *,,p' "$f" | head -1); fi
  if [ -n "$skip" ] || grep -q '^// GCC: undefined' "$f"; then
    # The program relies on a case C++ leaves undefined (a bool holding 2): gcc is not compared.
    if [ $((got & 255)) -ne $((want & 255)) ]; then
      failed=$((failed + 1)); lines+=("MISMATCH $name: exit $got, EXPECT $want (gcc not compared)"); return
    fi
    match=$((match + 1))
    if [ -n "$skip" ]; then lines+=("ok       $name: exit $got = EXPECT $want (gcc not compared: $skip)")
    else lines+=("ok       $name: exit $got = EXPECT $want (gcc not compared: undefined in C++)"); fi
    return
  fi
  if NFCXX_BACKEND=gcc ./nfcxx $std $flags "$f" -o "$tmp/$n.gcc" > /dev/null 2> "$tmp/$n.gccerr"; then
    sh -c "${tmo}"'"$0" > "$1" 2>/dev/null; exit $?' "$tmp/$n.gcc" "$tmp/$n.gcc.stdout"; gcc_rc=$?
  else
    gcc_rc=compile-error
  fi
  if [ $((got & 255)) -ne $((want & 255)) ]; then
    failed=$((failed + 1)); lines+=("MISMATCH $name: exit $got, EXPECT $want (gcc $gcc_rc)")
    return
  fi
  # Apple's clang rejects the alias attribute ("aliases are not supported on darwin"): the gcc backend cannot be compared.
  if [ "$gcc_rc" = compile-error ] && [ "$(uname -s)" = Darwin ] && grep -q 'aliases are not supported on darwin' "$tmp/$n.gccerr"; then
    match=$((match + 1)); lines+=("ok       $name: exit $got = EXPECT $want (gcc not compared: its host rejects aliases)"); return
  fi
  if [ "$gcc_rc" != "$((want & 255))" ] && [ "$gcc_rc" != "$want" ]; then
    failed=$((failed + 1)); lines+=("MISMATCH $name: path B matches EXPECT $want but gcc gives $gcc_rc")
    # the gcc backend's own stderr, so a host-only compile failure shows its message in the log
    [ "$gcc_rc" = compile-error ] && { lines+=("  gcc stderr:"); while IFS= read -r l; do lines+=("    $l"); done < "$tmp/$n.gccerr"; }
    return
  fi
  # A probe with a `// STDOUT: same` line prints (constructor and destructor order, ...): the output of the Path B
  # program must be byte for byte the output of the gcc backend's program.
  if grep -q '^// STDOUT: same' "$f" && ! cmp -s "$tmp/$n.stdout" "$tmp/$n.gcc.stdout"; then
    failed=$((failed + 1)); lines+=("MISMATCH $name: stdout differs from the gcc backend: $(diff "$tmp/$n.stdout" "$tmp/$n.gcc.stdout" | head -3 | tr '\n' '|')")
    return
  fi
  match=$((match + 1))
  lines+=("ok       $name: exit $got = EXPECT $want (gcc $gcc_rc)")
}

# run_multi <dir>: a program of several translation units (every *.cpp in the directory). Each unit goes through
# the pipeline separately, the objects are linked together, and the exit code must equal the // EXPECT: value of the
# unit that has one. This is where COMDAT/weak definitions (inline and template code in a shared header) must merge.
# The gcc backend (all units in one nfcxx call) must agree.
run_multi() {
  local d=$1 n name f b obj objs=() want got gcc_rc srcs=() exe rpath=
  total=$((total + 1))
  n=$(basename "$d"); name=${d#tests/}; exe=$tmp/multi_$n.exe
  for f in "$d"/*.cpp; do
    b=multi_${n}_$(basename "$f" .cpp); obj=$tmp/$b.o; srcs+=("$f")
    scripts/pathb-dump.rb --ir "$f" > "$tmp/$b.ir" 2> "$tmp/$b.fe" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: front end ($f): $(head -1 "$tmp/$b.fe")"); return; }
    "$mrb" "$emit" ${emit_opts[@]+"${emit_opts[@]}"} "$tmp/$b.ir" > "$tmp/$b.ssa" 2> "$tmp/$b.emit"; rc=$?
    if [ $rc = 3 ]; then refused=$((refused + 1)); lines+=("REFUSED  $name: $(head -1 "$tmp/$b.emit")"); return; fi
    if [ $rc != 0 ]; then failed=$((failed + 1)); lines+=("FAIL     $name: emitter: $(head -1 "$tmp/$b.emit")"); return; fi
    "$qbe" "$tmp/$b.ssa" > "$tmp/$b.s" 2> "$tmp/$b.qbe" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: $(basename "$qbe") rejected the emitted IL: $(head -1 "$tmp/$b.qbe")"); return; }
    "$mrb" "$emit" --append-weak "$tmp/$b.ssa" "$tmp/$b.s" "$qbe_target" 2> "$tmp/$b.aw"; rc=$?
    if [ $rc = 3 ]; then refused=$((refused + 1)); lines+=("REFUSED  $name: $(head -1 "$tmp/$b.aw")"); return; fi
    if [ $rc != 0 ]; then failed=$((failed + 1)); lines+=("FAIL     $name: append-weak: $(head -1 "$tmp/$b.aw")"); return; fi
    cc -c -o "$obj" "$tmp/$b.s" 2> "$tmp/$b.as" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: assembler: $(head -1 "$tmp/$b.as")"); return; }
    # `// SHARED: yes` in a unit: that unit goes into a shared library the program links against (its object has to
    # be valid in a shared object: thread-local definitions, for one).
    if grep -q '^// SHARED: yes' "$f"; then
      cc -shared -o "$tmp/libmulti_$n.so" "$obj" 2> "$tmp/$b.so.ld" || {
        failed=$((failed + 1)); lines+=("FAIL     $name: shared library: $(head -2 "$tmp/$b.so.ld" | tr '\n' ' ')"); return; }
      objs+=("$tmp/libmulti_$n.so"); rpath="-Wl,-rpath,$tmp"
    else
      objs+=("$obj")
    fi
  done
  # C files of the directory are compiled by the host C compiler (code Path B did not compile: the calling convention
  # of the two sides has to agree)
  for f in "$d"/*.c; do
    [ -e "$f" ] || continue
    b=multi_${n}_$(basename "$f" .c); obj=$tmp/$b.o; srcs+=("$f")
    cc -c -O1 -o "$obj" "$f" 2> "$tmp/$b.cc" || {
      failed=$((failed + 1)); lines+=("FAIL     $name: cc ($f): $(head -1 "$tmp/$b.cc")"); return; }
    objs+=("$obj")
  done
  if ! cc -o "$exe" "${objs[@]}" $shim $rpath "$ldrt" "$libdir/libC.a" $cxx_link_libs -lpthread -lm $atomic_link_lib 2> "$tmp/multi_$n.ld"; then
    failed=$((failed + 1)); lines+=("FAIL     $name: link: $(grep -m1 -o "multiple definition of .*\|undefined reference to .*" "$tmp/multi_$n.ld" || head -1 "$tmp/multi_$n.ld")"); return
  fi
  built=$((built + 1))
  sh -c "${tmo}"'"$0" > "$1" 2>/dev/null; exit $?' "$exe" "$tmp/multi_$n.stdout"; got=$?
  ran=$((ran + 1))
  want=$(for f in "$d"/*.cpp; do expect_of "$f"; done | head -1)
  if [ -z "$want" ]; then failed=$((failed + 1)); lines+=("FAIL     $name: no // EXPECT: line"); return; fi
  if grep -q '^// GCC: undefined' "$d"/*.cpp; then
    # as for a single program: the gcc backend is not compared (it cannot run this one, e.g. _Complex long double across
    # a C ABI boundary: EDG's C output passes it as a struct), only EXPECT is checked
    if [ $((got & 255)) -ne $((want & 255)) ]; then
      failed=$((failed + 1)); lines+=("MISMATCH $name: exit $got, EXPECT $want (gcc not compared)"); return
    fi
    match=$((match + 1)); lines+=("ok       $name: exit $got = EXPECT $want (gcc not compared), ${#objs[@]} translation units"); return
  fi
  gcc_rc=compile-error
  if NFCXX_BACKEND=gcc ./nfcxx "${srcs[@]}" -o "$tmp/multi_$n.gcc" > /dev/null 2> "$tmp/multi_$n.gccerr"; then
    sh -c "${tmo}"'"$0" > "$1" 2>/dev/null; exit $?' "$tmp/multi_$n.gcc" "$tmp/multi_$n.gcc.stdout"; gcc_rc=$?
  fi
  if [ $((got & 255)) -ne $((want & 255)) ]; then
    failed=$((failed + 1)); lines+=("MISMATCH $name: exit $got, EXPECT $want (gcc $gcc_rc)"); return
  fi
  if [ "$gcc_rc" != "$((want & 255))" ]; then
    failed=$((failed + 1)); lines+=("MISMATCH $name: path B matches EXPECT $want but gcc gives $gcc_rc"); return
  fi
  # `// STDOUT: same` in any unit of the program: the standard output must equal the gcc backend's, as for a single unit.
  if grep -q '^// STDOUT: same' "$d"/*.cpp && ! cmp -s "$tmp/multi_$n.stdout" "$tmp/multi_$n.gcc.stdout"; then
    failed=$((failed + 1)); lines+=("MISMATCH $name: stdout differs from the gcc backend: $(diff "$tmp/multi_$n.stdout" "$tmp/multi_$n.gcc.stdout" | head -3 | tr '\n' '|')"); return
  fi
  match=$((match + 1))
  lines+=("ok       $name: exit $got = EXPECT $want (gcc $gcc_rc), ${#objs[@]} translation units")
}

# Probe the harness: a stage 2 harness has no sizes on slots and the emitter says so.
probe=$(ls tests/cases/*.cpp | head -1)
scripts/pathb-dump.rb --ir "$probe" > "$tmp/probe.ir" 2>/dev/null
"$mrb" "$emit" ${emit_opts[@]+"${emit_opts[@]}"} "$tmp/probe.ir" > /dev/null 2> "$tmp/probe.err"; prc=$?
if [ $prc = 1 ] && grep -q "rebuild the harness" "$tmp/probe.err"; then
  echo "pathb-qbe: the harness at $cpfe is older than stage 3; rebuild it with scripts/setup-pathb.sh" >&2; exit 2
fi

# PATHB_QBE_ONLY=<grep -E pattern>: run only the programs whose path matches (a quick check of one probe).
selected() { [ -z "${PATHB_QBE_ONLY:-}" ] || printf '%s\n' "$1" | grep -qE "$PATHB_QBE_ONLY"; }
jobs=${PATHB_QBE_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
mkdir -p "$tmp/res"
idx=0
pids=()
launch_task() {
  local kind=$1 arg=$2 my_idx=$idx
  idx=$((idx + 1))
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.02; done
  # (a failure until the job has written its result: a job that is killed must not go unnoticed)
  echo "1 0 0 0 0 0 0 1" > "$tmp/res/$my_idx.counts"; echo "FAIL $arg ($kind): the job ended without a result" > "$tmp/res/$my_idx.lines"
  (
    total=0; built=0; ran=0; match=0; refused=0; failed=0; trapped=0; na=0; lines=()
    if [ "$kind" = multi ]; then run_multi "$arg"; else run_one "$arg" "$kind"; fi
    printf '%s %s %s %s %s %s %s %s\n' "$total" "$built" "$ran" "$match" "$trapped" "$na" "$refused" "$failed" > "$tmp/res/$my_idx.counts"
    printf '%s\n' "${lines[@]}" > "$tmp/res/$my_idx.lines"
  ) &
  pids+=($!)
}
for f in tests/pathb-qbe/cases/*.cpp tests/cases/*.cpp; do
  [ -e "$f" ] && selected "$f" && launch_task exit "$f"
done
for f in tests/pathb-qbe/traps/*.cpp; do [ -e "$f" ] && selected "$f" && launch_task trap "$f"; done
for d in tests/pathb-qbe/multi/*/; do [ -d "$d" ] && selected "$d" && launch_task multi "${d%/}"; done
for p in "${pids[@]}"; do wait "$p" 2>/dev/null || true; done
for ((i = 0; i < idx; i++)); do
  read -r c_tot c_bld c_ran c_mat c_trp c_na c_ref c_fld < "$tmp/res/$i.counts"
  total=$((total + c_tot)); built=$((built + c_bld)); ran=$((ran + c_ran))
  match=$((match + c_mat)); trapped=$((trapped + c_trp)); na=$((na + c_na))
  refused=$((refused + c_ref)); failed=$((failed + c_fld))
  [ -s "$tmp/res/$i.lines" ] && cat "$tmp/res/$i.lines"
done
echo
echo "pathb-qbe: $total programs: $built built, $ran ran, $match match EXPECT, $trapped trapped as required, $na not applicable on this host, $refused refused, $failed failed"
[ $failed = 0 ] || { echo "pathb-qbe: FAILED"; exit 1; }
echo "pathb-qbe: ok"
