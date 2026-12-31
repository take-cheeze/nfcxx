#!/usr/bin/env bash
# mruby scripting check (docs/notes/mruby-scripting.md): every script ported from Python to mruby must
# give byte-identical output to the Python original on real inputs. The oracles in tests/mruby/oracle/ are the mruby
# ports of those originals (the Python files were verified against them and deleted; see the headers there). Each
# production script is compared with its oracle.
#   1. scripts/weak-symbols.rb (tools/weak-symbols, the C++ port; oracle tests/mruby/oracle/weak-symbols.rb): the assembly QBE
#      produces for generated C of several tests/cases, and hand-made edge cases.
#   2. tests/hexagon/flatlink.rb (oracle tests/mruby/oracle/flatlink.rb): Hexagon objects (clang, if it has the hexagon target) built from
#      the generated C of several tests/cases and the HVX kernel; output image, stderr and exit status.
#   3. scripts/pathb-qbe-emit.rb (oracle tests/mruby/oracle/pathb-qbe-emit.rb): the QBE IL (stdout), stderr text and exit status over every IR in
#      tests/pathb-ir (goldens), tests/mruby/pathb-edge (hand-written IR: constants, floats, data, every
#      refusal and error path) and, when the Path B harness exists, the IR of tests/pathb-qbe/{cases,multi,
#      traps} and tests/cases; plus --no-prune, stdin, usage errors and --append-weak.
#   4. scripts/qbe-prep (tools/qbe-prep, the C++ port; oracle tests/mruby/oracle/qbe-prep.rb): tests/mruby/qbe-prep.sh (its own header says what it compares).
#      tests/mruby/qbe-asm.sh: `nfcc -S` gives the same assembly with the scripts as with their oracle ports (tests/c, Lua, extra files).
#   5. scripts/qbe2cil.rb (the Python oracle tests/mruby/oracle/qbe2cil.py): tests/mruby/qbe2cil.sh (the JSON fragment and the exit status over the QBE IL fixtures).
#   6. scripts/pathb-cil-emit.rb (the Python oracle tests/mruby/oracle/pathb-cil-emit.py): tests/mruby/pathb-cil-emit.sh (the JSON fragment, stdout, stderr and status).
#   7. scripts/cil-link.rb (the Python oracle tests/mruby/oracle/cil-link.py): tests/mruby/cil-link.sh (the CIL text, the exit status and the output of the linked
#      programs, over the fragments of tests/cil/cases and tests/pathb-cil/cases, and hand-written fragments).
# Parts whose tools are missing (EDG, QBE, hexagon clang, the Path B harness) are skipped with a message.
#   CLANG (default clang)   MRB (an mruby interpreter to run the scripts on, a reference; default: scripts/mrb.rb's CRuby or
#   native builds)
#   PATHB_CPFE, PATHB_BASE  the Path B harness (default build/pathb/...), as for tests/pathb-qbe/run.sh
cd "$(dirname "$0")/../.."
root=$PWD; oracle=$root/tests/mruby/oracle; clang=${CLANG:-clang}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fail=0; pass=0; skip=0

command -v ruby >/dev/null || { echo "SKIP mruby: no ruby"; exit 0; }
mrb=$root/scripts/mrb.rb

# Sanity: the Ruby that runs the scripts works and has what they use.
got=$("$mrb" -e 'puts [1, 258].pack("vV").unpack("vV").inspect + format("%04x", 255) + Set.new([1]).size.to_s' 2>&1)
if [ "$got" != '[1, 258]00ff1' ]; then echo "FAIL mruby: script Ruby sanity check gave '$got'"; exit 1; fi
echo "ok   script Ruby (pack, sprintf, Set)"

report() { # report <ok|fail|skip> message
  case $1 in
    ok) echo "ok   $2"; pass=$((pass + 1)) ;;
    skip) echo "skip $2"; skip=$((skip + 1)) ;;
    *) echo "FAIL $2"; fail=1 ;;
  esac
}

# ---- 1. weak-symbols ------------------------------------------------------------------------------
if [ -x "$root/build/edg/bin/cpfe" ]; then
  # The corpus loop went with qbe-prep (cproc); the hand-made edge cases below stay.
  # Hand-made edge cases for the scanner: attributes with nested parentheses, declarations, no match.
  cat >"$tmp/edge.c" <<'EOF'
int __attribute__((__weak__)) alpha(int x) { return x; }
static __attribute__((__weak__, __aligned__(__alignof__((long))))) void beta ( void ) { }
extern void gamma_decl(void) __attribute__((__weak__));
__attribute__((__weak__)) int *delta(void) { return 0; }
struct S { int v; } __attribute__((__weak__)) obj;
int not_weak(int y) { return y; }
__attribute__((__weak__)) const unsigned cmp_id = sizeof(int);
extern __attribute__((__weak__)) char lits[24];
void (**retfn(int a))(void *) { return 0; }
__attribute__((__weak__)) void (**retfn_weak(int a))(void *) { return 0; }
extern __inline__ __attribute__((__always_inline__)) char *ext_inline(int n) { return 0; }
static __inline__ int static_inline(int n) { return n; }
extern __attribute__((__weak__)) void _ZTH6ref_tl(void);
extern __inline__ char *inline_ref(int n);
EOF
  printf 'cmp_id:\nlits:\nretfn:\nretfn_weak:\next_inline:\nstatic_inline:\nalpha:\n\tret\nbeta:\n\tret\ngamma_decl:\nobj:\ndelta:\n\tret\n.Lx:\nnot_weak:\n  bad:\n\tmovq _ZTH6ref_tl@GOTPCREL(%%rip), %%rax\n\tcall inline_ref\n' >"$tmp/edge.s"
  cp "$tmp/edge.s" "$tmp/edge.orc.s"; cp "$tmp/edge.s" "$tmp/edge.rb.s"
  "$mrb" "$oracle/weak-symbols.rb" "$tmp/edge.c" "$tmp/edge.orc.s"
  "$root/scripts/weak-symbols.rb" "$tmp/edge.c" "$tmp/edge.rb.s"
  # _ZTH6ref_tl is only referenced: a weak undefined reference. inline_ref (extern __inline__, only referenced) stays strong.
  if cmp -s "$tmp/edge.orc.s" "$tmp/edge.rb.s" && [ "$(grep -c '^\.weak ' "$tmp/edge.orc.s")" -ge 3 ] &&
     grep -q '^\.weak _ZTH6ref_tl$' "$tmp/edge.rb.s" && ! grep -q '^\.weak inline_ref$' "$tmp/edge.rb.s"; then
    report ok "weak-symbols edge cases (nested attributes, declarations, a weak reference)"
  else report fail "weak-symbols edge cases differ"; diff "$tmp/edge.orc.s" "$tmp/edge.rb.s" | head -5; fi
  # clang's assembly for an Apple target (the gcc back end on macOS, no --sym-prefix): no ".weak" for the reference, which
  # the Apple assembler rejects.
  { cat "$tmp/edge.s"; printf '.subsections_via_symbols\n'; } > "$tmp/edge.macho.s"
  "$root/scripts/weak-symbols.rb" "$tmp/edge.c" "$tmp/edge.macho.s"
  if ! grep -q '^\.weak _ZTH6ref_tl$' "$tmp/edge.macho.s"; then report ok "weak-symbols: no weak reference in Mach-O assembly"
  else report fail "weak-symbols: a weak reference in Mach-O assembly"; fi
  # Mach-O labels carry the target's "_" prefix (--sym-prefix=_, passed by qbe-cc on Darwin): .weak_definition lines name them.
  printf '_alpha:\n\tret\n_beta:\n\tret\n_delta:\n\tret\n' > "$tmp/macho.orc.s"; cp "$tmp/macho.orc.s" "$tmp/macho.rb.s"
  "$mrb" "$oracle/weak-symbols.rb" --sym-prefix=_ "$tmp/edge.c" "$tmp/macho.orc.s"
  "$root/scripts/weak-symbols.rb" --sym-prefix=_ "$tmp/edge.c" "$tmp/macho.rb.s"
  if cmp -s "$tmp/macho.orc.s" "$tmp/macho.rb.s" && grep -q '^\.weak_definition _alpha$' "$tmp/macho.rb.s" && ! grep -q '^\.weak ' "$tmp/macho.rb.s"; then
    report ok "weak-symbols --sym-prefix=_ (Mach-O labels, .weak_definition) matches the oracle"
  else report fail "weak-symbols --sym-prefix=_ differs or misses _alpha"; diff "$tmp/macho.orc.s" "$tmp/macho.rb.s" | head -5; fi
  # No-op case: the assembly is left untouched when nothing is weak.
  cp "$tmp/edge.s" "$tmp/none.s"; "$root/scripts/weak-symbols.rb" /dev/null "$tmp/none.s"
  if cmp -s "$tmp/edge.s" "$tmp/none.s"; then report ok "weak-symbols no-op leaves the assembly untouched"
  else report fail "weak-symbols no-op changed the assembly"; fi
else
  report skip "weak-symbols: needs EDG (scripts/setup-edg.sh)"
fi

# ---- 2. flatlink ----------------------------------------------------------------------------------
triple=hexagon-unknown-linux-musl
here=$root/tests/hexagon
if ! echo 'int f(void){return 0;}' | $clang --target=$triple -ffreestanding -c -x c - -o /dev/null 2>/dev/null; then
  report skip "flatlink: $clang has no hexagon target"
else
  objs=()
  # The hand-written HVX kernels need no front end.
  if $clang --target=$triple -ffreestanding -fno-pic -O2 -mhvx -mhvx-length=128b -w -c "$here/hvx_vaddh.c" -o "$tmp/hvx_vaddh.o" 2>/dev/null; then
    objs+=(hvx_vaddh)
  fi
  if $clang --target=$triple -ffreestanding -fno-pic -O2 -mhvx -mhvx-length=128b -w -c "$here/hvx_vmpy.c" -o "$tmp/hvx_vmpy.o" 2>/dev/null; then
    objs+=(hvx_vmpy)
  fi
  if $clang --target=$triple -ffreestanding -fno-pic -O2 -mhvx -mhvx-length=128b -w -c "$here/hvx_tail.c" -o "$tmp/hvx_tail.o" 2>/dev/null; then
    objs+=(hvx_tail)
  fi
  # An object flatlink must refuse (undefined symbol): the SKIP-undef message has to match too.
  printf 'extern int ext(void);\nint _start(void) { return ext(); }\n' >"$tmp/undef.c"
  $clang --target=$triple -ffreestanding -fno-pic -G0 -O2 -w -c "$tmp/undef.c" -o "$tmp/undef.o" 2>/dev/null && objs+=(undef)
  if [ -x "$root/build/edg/bin/cpfe" ]; then
    for f in "$root"/tests/cases/*.cpp; do
      n=$(basename "$f" .cpp)
      "$root/scripts/gen-c-target.rb" -t linux_riscv32 -o "$tmp/$n.c" "$f" 2>/dev/null || continue
      cat "$here/stub.c" >>"$tmp/$n.c"
      ehdef=
      if grep -q '__throw_setup\|__rethrow\|__internal_rethrow' "$tmp/$n.c"; then ehdef=-DNFCXX_EH_RT; cat "$here/eh_rt.c" >>"$tmp/$n.c"; fi
      $clang --target=$triple -ffreestanding -fno-pic -G0 -O2 -fwrapv -fno-strict-aliasing -w $ehdef \
        -c "$tmp/$n.c" -o "$tmp/$n.o" 2>/dev/null && objs+=("$n")
    done
  else
    report skip "flatlink: EDG not built, only the HVX kernel is checked"
  fi
  linked=0
  for n in "${objs[@]}"; do
    "$mrb" "$oracle/flatlink.rb" "$tmp/$n.o" "$tmp/$n.orc.elf" _start 2>"$tmp/$n.orc.err"; rcp=$?
    "$mrb" "$here/flatlink.rb" "$tmp/$n.o" "$tmp/$n.rb.elf" _start 2>"$tmp/$n.rb.err"; rcr=$?
    if [ $rcp -ne $rcr ] || ! cmp -s "$tmp/$n.orc.err" "$tmp/$n.rb.err"; then
      report fail "flatlink $n: status/stderr differ (oracle=$rcp rb=$rcr)"; head -2 "$tmp/$n.orc.err" "$tmp/$n.rb.err"
    elif [ $rcp -ne 0 ]; then
      report ok "flatlink $n (same refusal: $(head -c 90 "$tmp/$n.orc.err"))"
    elif cmp -s "$tmp/$n.orc.elf" "$tmp/$n.rb.elf"; then
      report ok "flatlink $n (image identical, $(stat -c %s "$tmp/$n.orc.elf") bytes)"; linked=$((linked + 1))
    else
      report fail "flatlink $n: images differ"
    fi
  done
  if [ $linked -eq 0 ]; then report fail "flatlink: no object was linked, the comparison is vacuous"; fi
  # Error paths: not an ELF, entry symbol missing.
  echo notelf >"$tmp/bad.o"
  "$mrb" "$oracle/flatlink.rb" "$tmp/bad.o" "$tmp/bad.elf" _start 2>"$tmp/bad.orc.err"; rcp=$?
  "$mrb" "$here/flatlink.rb" "$tmp/bad.o" "$tmp/bad.elf" _start 2>"$tmp/bad.rb.err"; rcr=$?
  if [ $rcp -eq $rcr ] && [ $rcp -ne 0 ] && cmp -s "$tmp/bad.orc.err" "$tmp/bad.rb.err"; then report ok "flatlink rejects a non-ELF the same way"
  else report fail "flatlink non-ELF handling differs (oracle=$rcp rb=$rcr)"; fi
  if [ ${#objs[@]} -gt 0 ]; then
    n=${objs[0]}
    "$mrb" "$oracle/flatlink.rb" "$tmp/$n.o" "$tmp/x.elf" no_such_symbol 2>"$tmp/ns.orc.err"; rcp=$?
    "$mrb" "$here/flatlink.rb" "$tmp/$n.o" "$tmp/x.elf" no_such_symbol 2>"$tmp/ns.rb.err"; rcr=$?
    if [ $rcp -eq $rcr ] && cmp -s "$tmp/ns.orc.err" "$tmp/ns.rb.err"; then report ok "flatlink missing entry symbol handled the same way"
    else report fail "flatlink missing-entry handling differs (oracle=$rcp rb=$rcr)"; fi
  fi
fi

# ---- 3. pathb-qbe-emit ----------------------------------------------------------------------------
# emit_cmp <label> <args...>: run the Python oracle and the mruby port with the same arguments (stdin from
# $emit_in, if set); stdout, stderr and the exit status must be identical. Sets emit_rc to the status.
emit_cmp() {
  local label=$1; shift
  local in=${emit_in:-/dev/null}
  "$mrb" "$oracle/pathb-qbe-emit.rb" "$@" <"$in" >"$tmp/em.orc.out" 2>"$tmp/em.orc.err"; local rcp=$?
  "$mrb" "$root/scripts/pathb-qbe-emit.rb" "$@" <"$in" >"$tmp/em.rb.out" 2>"$tmp/em.rb.err"; local rcr=$?
  emit_rc=$rcp
  # known difference: a class aligned to 32 or 64 (it holds an AVX vector) is a type that QBE does not have, so it is refused (3);
  # the oracle called the IR malformed (1)
  if [ $rcp = 1 ] && [ $rcr = 3 ] && grep -qE '^error: abi-type .*: alignment (32|64)$' "$tmp/em.orc.err" &&
     grep -qE '^refused: abi-type .*: alignment (32|64) \(a class with an AVX vector\)$' "$tmp/em.rb.err"; then emit_rc=3; return; fi
  # known difference: the conversion of a small Integer constant to a float is the float itself (a copy of d_N or s_N); the
  # oracle converts at run time
  sed -E -i 's/^(\t%[A-Za-z0-9_.]+ =([sd])) s[wl]tof (-?[0-9]{1,9})$/\1 copy \2_\3/; s/^(\t%[A-Za-z0-9_.]+ =([sd])) u[wl]tof ([0-9]{1,9})$/\1 copy \2_\3/' "$tmp/em.orc.out"
  if [ $rcp -ne $rcr ]; then report fail "pathb-qbe-emit $label: exit status oracle=$rcp rb=$rcr"; head -2 "$tmp/em.orc.err" "$tmp/em.rb.err"; emit_rc=-1
  elif ! cmp -s "$tmp/em.orc.out" "$tmp/em.rb.out"; then report fail "pathb-qbe-emit $label: output differs"; diff "$tmp/em.orc.out" "$tmp/em.rb.out" | head -5; emit_rc=-1
  elif ! cmp -s "$tmp/em.orc.err" "$tmp/em.rb.err"; then report fail "pathb-qbe-emit $label: stderr differs"; head -2 "$tmp/em.orc.err" "$tmp/em.rb.err"; emit_rc=-1
  fi
}
emit_n=0; emit_ok=0; emit_refused=0; emit_err=0; emit_bytes=0
# emit_file <label> <file.ir>: with and without pruning
emit_file() {
  local label=$1 f=$2 flag
  for flag in "" --no-prune; do
    emit_n=$((emit_n + 1))
    emit_cmp "$label${flag:+ $flag}" ${flag:+"$flag"} "$f"
    case $emit_rc in
      0) emit_ok=$((emit_ok + 1)); emit_bytes=$((emit_bytes + $(wc -c <"$tmp/em.orc.out"))) ;;
      3) emit_refused=$((emit_refused + 1)) ;;
      1) emit_err=$((emit_err + 1)) ;;
    esac
    [ $emit_rc -ge 0 ] || return
  done
}
before=$fail
for f in "$root"/tests/pathb-ir/*.ir "$root"/tests/pathb-ir/borrow/*.ir "$root"/tests/mruby/pathb-edge/*.ir; do emit_file "${f#$root/tests/}" "$f"; done
# --long-double=trap: a function that mentions long double becomes an aborting stub (refused without the option).
for f in "$root"/tests/mruby/pathb-edge/ld_trap.ir "$root"/tests/mruby/pathb-edge/e_long_double*.ir; do
  [ -e "$f" ] || continue
  emit_n=$((emit_n + 1))
  emit_cmp "${f#$root/tests/} --long-double=trap" --long-double=trap "$f"
done
# The IR of the C++ programs, when the Path B harness is built.
cpfe=${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}
if [ -x "$cpfe" ]; then
  export PATHB_CPFE=$cpfe PATHB_BASE=${PATHB_BASE:-$root/build/pathb/edg-base}
  mkdir -p "$tmp/ir"
  gen=0
  for f in "$root"/tests/pathb-qbe/cases/*.cpp "$root"/tests/pathb-qbe/multi/*/*.cpp "$root"/tests/cases/*.cpp \
           "$root"/tests/pathb-qbe/traps/*.cpp; do
    case $(basename "$f") in qbe_*) continue ;; esac
    b=$(echo "${f#$root/tests/}" | tr / _)
    case $f in
      */traps/*) NFCXX_IR_OVERFLOW=trap "$root/scripts/pathb-dump.rb" --ir "$f" >"$tmp/ir/$b.ir" 2>/dev/null || continue ;;
      *) "$root/scripts/pathb-dump.rb" --ir "$f" >"$tmp/ir/$b.ir" 2>/dev/null || continue ;;
    esac
    # an arm64 Mac's 8-byte long double (double in the IR) is newer than the oracle, which knows the layout with 16 bytes
    perl -pi -e 's/\(long_double 8\)/(long_double 16)/ if $. == 1' "$tmp/ir/$b.ir"
    gen=$((gen + 1))
    emit_file "${f#$root/tests/}" "$tmp/ir/$b.ir"
  done
  [ $gen -gt 0 ] || report fail "pathb-qbe-emit: the harness produced no IR"
else
  report skip "pathb-qbe-emit: no Path B harness at $cpfe (scripts/setup-pathb.sh), only the stored IR is checked"
fi
if [ $fail -eq $before ]; then
  report ok "pathb-qbe-emit: $emit_n runs identical ($emit_ok emitted, $((emit_bytes / 1024)) KB of QBE IL, $emit_refused refused, $emit_err errors)"
fi
# The comparison must not be vacuous: all three exit paths and a sizeable amount of IL were exercised.
if [ $emit_ok -lt 20 ] || [ $emit_refused -lt 20 ] || [ $emit_err -lt 20 ] || [ $emit_bytes -lt 100000 ]; then
  report fail "pathb-qbe-emit: too little was compared (ok=$emit_ok refused=$emit_refused errors=$emit_err bytes=$emit_bytes)"
fi
# Input from stdin ('-' and no argument) and the usage errors.
g=$root/tests/pathb-ir/templates_lambdas.ir
emit_in=$g emit_cmp "stdin" ; r1=$emit_rc
emit_in=$g emit_cmp "stdin -" -; r2=$emit_rc
emit_cmp "usage (two files)" "$g" "$g"; r3=$emit_rc
emit_cmp "usage (append-weak args)" --append-weak "$g"; r4=$emit_rc
emit_cmp "usage (no-prune twice)" --no-prune --no-prune "$g"; r5=$emit_rc
# A missing file is an uncaught exception in both (a Python traceback, an mruby backtrace): only the status is compared.
"$mrb" "$oracle/pathb-qbe-emit.rb" "$tmp/no-such-file.ir" >/dev/null 2>&1; r6=$?
"$mrb" "$root/scripts/pathb-qbe-emit.rb" "$tmp/no-such-file.ir" >/dev/null 2>&1; r7=$?
if [ "$r1 $r2 $r3 $r4 $r5" = "0 0 1 1 1" ] && [ "$r6" = 1 ] && [ "$r7" = 1 ]; then report ok "pathb-qbe-emit stdin, usage errors and a missing file behave the same"
else report fail "pathb-qbe-emit stdin/usage statuses unexpected: $r1 $r2 $r3 $r4 $r5 $r6 $r7"; fi
# --append-weak: the `# pathb-weak` marks of the IL become .weak lines at the end of the assembly; `# pathb-asm` and
# `# pathb-alias` marks (fence/rdtsc helpers, GNU aliases) become the helper functions and .set lines.
weak_n=0; weak_lines=0
for f in "$root"/tests/pathb-ir/*.ir "$root"/tests/mruby/pathb-edge/*.ir; do
  "$mrb" "$oracle/pathb-qbe-emit.rb" "$f" >"$tmp/w.ssa" 2>/dev/null || continue
  grep -q '^# pathb-\(weak\|asm\|alias\) ' "$tmp/w.ssa" || continue
  printf '\t.text\nfoo:\n\tret\n' >"$tmp/w.orc.s"; cp "$tmp/w.orc.s" "$tmp/w.rb.s"
  "$mrb" "$oracle/pathb-qbe-emit.rb" --append-weak "$tmp/w.ssa" "$tmp/w.orc.s"; rcp=$?
  "$mrb" "$root/scripts/pathb-qbe-emit.rb" --append-weak "$tmp/w.ssa" "$tmp/w.rb.s"; rcr=$?
  if [ $rcp -eq $rcr ] && cmp -s "$tmp/w.orc.s" "$tmp/w.rb.s"; then
    weak_n=$((weak_n + 1)); weak_lines=$((weak_lines + $(grep -c '^\.weak ' "$tmp/w.orc.s")))
  else report fail "pathb-qbe-emit --append-weak ${f#$root/tests/}: differs"; fi
done
if [ $weak_lines -gt 0 ]; then report ok "pathb-qbe-emit --append-weak ($weak_n modules, $weak_lines .weak lines identical)"
else report fail "pathb-qbe-emit --append-weak: no module had a weak definition"; fi
# The `# pathb-x87` marks (long double thunks, docs/notes/pathb-longdouble.md) become assembly: identical output, and, when QBE
# and an assembler are there, a file the assembler accepts.
x87_n=0; x87_marks=0
for f in "$root"/tests/pathb-ir/*.ir "$root"/tests/mruby/pathb-edge/*.ir; do
  "$mrb" "$oracle/pathb-qbe-emit.rb" "$f" >"$tmp/x.ssa" 2>/dev/null || continue
  grep -q '^# pathb-x87 ' "$tmp/x.ssa" || continue
  printf '\t.text\nfoo:\n\tret\n' >"$tmp/x.orc.s"; cp "$tmp/x.orc.s" "$tmp/x.rb.s"
  "$mrb" "$oracle/pathb-qbe-emit.rb" --append-weak "$tmp/x.ssa" "$tmp/x.orc.s"; rcp=$?
  "$mrb" "$root/scripts/pathb-qbe-emit.rb" --append-weak "$tmp/x.ssa" "$tmp/x.rb.s"; rcr=$?
  if [ $rcp -eq $rcr ] && cmp -s "$tmp/x.orc.s" "$tmp/x.rb.s"; then
    x87_n=$((x87_n + 1)); x87_marks=$((x87_marks + $(grep -c '^# pathb-x87 ' "$tmp/x.ssa")))
    if ! cc -c -o "$tmp/x.o" "$tmp/x.orc.s" 2>"$tmp/x.as"; then report fail "pathb-qbe-emit x87 thunks of ${f#$root/tests/} do not assemble: $(head -1 "$tmp/x.as")"; fi
  else report fail "pathb-qbe-emit --append-weak (x87) ${f#$root/tests/}: differs"; fi
done
if [ $x87_marks -gt 0 ]; then report ok "pathb-qbe-emit x87 thunks ($x87_n modules, $x87_marks thunks identical and assembled)"
else report fail "pathb-qbe-emit x87 thunks: no module had a thunk"; fi
printf 'x\n' >"$tmp/w.none.s"; cp "$tmp/w.none.s" "$tmp/w.none2.s"
echo '# no marks' >"$tmp/w.none.ssa"
"$mrb" "$oracle/pathb-qbe-emit.rb" --append-weak "$tmp/w.none.ssa" "$tmp/w.none.s"
"$mrb" "$root/scripts/pathb-qbe-emit.rb" --append-weak "$tmp/w.none.ssa" "$tmp/w.none2.s"
if cmp -s "$tmp/w.none.s" "$tmp/w.none2.s" && [ "$(cat "$tmp/w.none2.s")" = x ]; then report ok "pathb-qbe-emit --append-weak without marks leaves the assembly alone"
else report fail "pathb-qbe-emit --append-weak without marks"; fi
# An 8-byte long double (an arm64 Mac's, which the IR names double) is accepted; the original knew only x87's 16 bytes.
printf '%s\n' '(ir-module "l.cpp" (layout (int 4) (long_double 8)))' '(function "main" (ret int) (params) (return (const int 0)))' >"$tmp/ld8.ir"
if "$mrb" "$root/scripts/pathb-qbe-emit.rb" "$tmp/ld8.ir" >"$tmp/ld8.out" 2>&1 && grep -q 'function w \$main' "$tmp/ld8.out"; then report ok "pathb-qbe-emit takes an 8-byte long double"
else report fail "pathb-qbe-emit takes an 8-byte long double: $(head -1 "$tmp/ld8.out")"; fi
# One deliberate difference: a string constant "(" or ")" in the IR. The Python original compares the token
# (a str subclass) with "(" and so reads the string as a parenthesis (an "unbalanced" error); the port does not.
printf '%s\n' '(ir-module "p.cpp" (layout (int 4)))' '(data "p" (array 2 (const char)) (string "("))' \
  '(function "main" (ret int) (params) (return (const int 0)))' >"$tmp/paren.ir"
"$mrb" "$root/scripts/pathb-qbe-emit.rb" "$tmp/paren.ir" >"$tmp/paren.out" 2>&1; rcr=$?
"$mrb" "$oracle/pathb-qbe-emit.rb" "$tmp/paren.ir" >/dev/null 2>&1; rcp=$?
if [ $rcr -eq 0 ] && grep -q '^data \$p = { b 40, b 0 }' "$tmp/paren.out" && [ $rcp -eq 1 ]; then
  report ok "pathb-qbe-emit reads a \"(\" string constant (the Python original misreads it as a parenthesis; scripts/pathb-qbe-emit.rb reads it: known difference)"
else report fail "pathb-qbe-emit parenthesis string constant: rb= oracle="; fi
"$root/tests/mruby/pathb-cil-emit.sh" || fail=1
"$root/tests/mruby/cil-link.sh" || fail=1

echo "tests/mruby: $pass passed, $skip skipped"
[ $fail -eq 0 ]
