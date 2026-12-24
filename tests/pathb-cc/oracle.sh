#!/usr/bin/env bash
# Path B compiler: one C++ file to an object file.
#   EDG front end (lowered IL) -> typed IR (be/nfcxx_ir.c) -> QBE IL -> QBE -> assembler
#   the QBE IL is the SSA route (scripts/pathb-ssa-build) by default; --emitter=mruby selects scripts/pathb-qbe-emit.rb
#   (run by scripts/mrb.rb), and a unit the SSA route does not fully emit falls back to it with a message on stderr.
#   The mruby pipeline is what tests/pathb-qbe/run.sh validates. Hosted by default (the host g++'s C++ library headers, see scripts/host-sys.rb).
# Usage: scripts/pathb-cc [options] [-std=c++NN] [-I dir | -Idir] [-Dmacro] [-Umacro] [--freestanding] file.cpp -o out.o
# The options below are what the nfcxx driver passes; each has an environment variable as a fallback (for scripts and tests that
# predate the flag), and the flag wins when both are given.
#   --keep=DIR       (PATHB_KEEP)  keep file.ir, file.ssa and file.s there
#   --timeout=SEC    (NFCXX_PATHB_TIMEOUT)  a stage (the front end, the SSA route) that runs over SEC seconds (default 300; 0: no limit)
#                    is stopped with status 124: the driver builds the program with gcc after any status but 0, so a stuck stage must end
#                    (the front end once looped on a type name over 300 bytes; the largest STL test takes 50 s). Needs timeout(1).
#   --safe-pointers  (NFCXX_SAFE_POINTERS=1)  -fsafe-pointers: the emitter checks pointer arithmetic and accesses (docs/notes/safe-pointers.md);
#                    the IR carries (loc ...) lines for the reports. Link with $(scripts/safeptr-rt.rb) first.
#   --asan           (NFCXX_PATHB_ASAN=1)  -fsanitize=address (docs/notes/asan-plan.md): the SSA emitter calls libasan's __asan_load/store checks before
#                    each access through a computed address. Link the program with -fsanitize=address. Not with the mruby emitter or -fsafe-pointers.
#   --sanitize=LIST  (NFCXX_IR_SANITIZE)  the checks of -fsanitize=undefined (docs/notes/ubsan.md), made by the front end (pathb-dump)
#   --ir-opt=LIST    the IR passes (scripts/pathb-ir-opt.rb), below; default inline; --ir-opt=none turns them off;
#                    --ir-opt-max=BYTES (NFCXX_IR_OPT_MAX)
#                    With the inliner the pass also gets --shrink-eh-frames and, for the SSA emitter without --asan and --safe-pointers,
#                    --scope-facts (docs/notes/pathb-ir-passes.md): smaller EH entries and stack slots of inlined bodies that share frames
#   --emitter=ssa|mruby  (NFCXX_PATHB_EMITTER)  the QBE IL emitter
#   --i386           the 32-bit x86 target (ILP32: long and pointers are 4 bytes, long long 8 on 4; the front end's --target=linux_i686 --freestanding),
#                    QBE's i386 target, and a 32-bit object (cc -m32). With --regparm=3: gcc's -mregparm=3 (QBE's i386_regparm3), as the
#                    kernel builds its real-mode code; with --m16 the code is for real mode (.code16gcc: gas adds the operand and address
#                    size prefixes, gcc's -m16). -march=i386 is what QBE's i386 code is. The SSA emitter only; no floating point (QBE's i386
#                    has none yet), no long double, no thread-local objects, no checks on null, shifts and bounds (a bare target has no runtime
#                    to trap into: scripts/pathb-ssa-qbe.rb, Qbe.ptr32). docs/notes/nfcc-pathb.md, 3rd/qbe/doc/i386.txt.
#   --long-double=trap  (PATHB_LONG_DOUBLE=trap, or NFCXX_LONG_DOUBLE=trap)  a function of a hand-written IR that mentions the scalar type long_double
#                    becomes a stub that aborts when run. long double itself is supported (docs/notes/pathb-longdouble.md): link the
#                    object with $(scripts/pathb-ldrt.rb) (the helpers in be/nfcxx_ldrt.c; the driver and the test scripts do)
# Exit status: 0 done; 3 the IR has a node, type or marker the emitter refuses (reason on stderr); anything else failed.
# Needs the Path B harness (scripts/setup-pathb.sh; PATHB_CPFE, PATHB_BASE) and a code generator (tools/pathb-cg, or QBE=PATH).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
[ -x "$qbe" ] || { echo "pathb-cc: no code generator (QBE, or scripts/pathb-cg.rb)" >&2; exit 2; }
# The QBE target (PATHB_QBE_TARGET, else the host's): the append step takes the helpers of that target (scripts/host-sys.rb).
. "$root/scripts/host-sys.sh"
qbe_t=(); [ -n "${PATHB_QBE_TARGET:-}" ] && qbe_t=(-t "$PATHB_QBE_TARGET")
qbe_target=${PATHB_QBE_TARGET:-$(host_qbe_target)}

# The settings (variables are the defaults, flags override)
opts=(); src=""; out=""
safe_on=0; [ "${NFCXX_SAFE_POINTERS:-0}" != 1 ] || safe_on=1
asan_on=0; [ "${NFCXX_PATHB_ASAN:-0}" != 1 ] || asan_on=1
passes=inline,hoist-pure; ir_opt_max=${NFCXX_IR_OPT_MAX:-268435456}   # the default; --ir-opt=LIST changes it, none or off turns the passes off
passes_given=0
pic=(); nopie=(); asopt=()
i386=0; regparm=0; m16=0
emitter=${NFCXX_PATHB_EMITTER:-ssa}
nofp=0; nounwind=0; vectorize=0; avx2=0; trapchk=0; trapimp=0; uchar=0; ld_trap=0; [ "${PATHB_LONG_DOUBLE:-${NFCXX_LONG_DOUBLE:-}}" != trap ] || ld_trap=1
keep=${PATHB_KEEP:-}
timeout_s=${NFCXX_PATHB_TIMEOUT:-300}
dump_opts=()
while [ $# -gt 0 ]; do
  case $1 in
    -o) out=$2; shift ;;
    --safe-pointers) safe_on=1 ;;
    --asan) asan_on=1 ;;
    --no-pie) nopie=(--no-pie) ;;   # -fno-PIE: a function address is the symbol itself, not a cell (scripts/pathb-ssa-qbe.rb, Qbe.no_pie)
    --i386|--target=linux_i686) i386=1 ;;
    --regparm=3) regparm=1 ;;
    --regparm=*) echo "pathb-cc: $1: only -mregparm=3 is supported" >&2; exit 2 ;;
    --m16) m16=1 ;;
    --pic) pic=(--pic) ;;   # -fPIC: the objects go into a shared object (scripts/pathb-ssa-qbe.rb, Qbe.pic)
    --sanitize=*) dump_opts+=("$1") ;;
    --dialect=*) opts+=("$1") ;;   # the EDG front-end mode (g++ or clang), as nfcxx's --dialect
    --diag_*) opts+=("$1") ;;   # EDG diagnostic options (nfcxx's -Wno-narrowing: --diag_warning=narrowing_conversion), for pathb-dump
    --gnu-version=*|--gnu_version=*) opts+=("$1") ;;   # the GNU version EDG emulates (nfcxx --freestanding passes 130000)
    --ir-opt=*) passes=${1#--ir-opt=}; passes_given=1 ;;
    --ir-opt-max=*) ir_opt_max=${1#--ir-opt-max=} ;;
    --emitter=*) emitter=${1#--emitter=} ;;
    --long-double=trap) ld_trap=1 ;;
    --trap-checks) trapchk=1 ;;   # a failed check is ud2, not a call of abort (also implied by -ffreestanding, -nostdinc, -mno-sse)
    --no-fp) nofp=1 ;;          # -mno-sse: qbe -n, and the assembly is refused when it uses SSE or x87 (status 5)
    --as-opt=*) asopt+=("${1#--as-opt=}") ;;   # an option of the assembler step (nfcc's -Wa,*): the host cc assembling QBE's output gets it
    --no-unwind) nounwind=1 ;;  # -fno-asynchronous-unwind-tables: qbe -U, no .cfi directives
    --vectorize) vectorize=1 ;;
    --avx2) avx2=1 ;;            # with --vectorize: qbe -Y, the 256-bit (AVX2) loops; amd64_sysv, see 3rd/qbe vec.c  # -ftree-vectorize: qbe -V, the loop vectorizer (3rd/qbe vec.c; amd64_sysv only)
    -funsigned-char|-fno-signed-char) uchar=1; opts+=("$1") ;;   # gcc's options, read by pathb-dump; plain char is then unsigned_char in the IR
    -fsigned-char|-fno-unsigned-char) uchar=0; opts+=("$1") ;;
    -nostdinc|-ffreestanding) trapimp=1; opts+=("$1") ;;
    -fshort-wchar) opts+=("$1") ;;
    -ftrivial-auto-var-init=zero|-ftrivial-auto-var-init=uninitialized) dump_opts+=("$1") ;;   # the IR zeroes a local without an initializer (be/nfcxx_ir.c)
    -isystem|-idirafter) opts+=("$1" "$2"); shift ;;
    -isystem?*|-idirafter?*) opts+=("$1") ;;
    --keep=*) keep=${1#--keep=} ;;
    --timeout=*) timeout_s=${1#--timeout=} ;;
    -I|-D|-U) opts+=("$1$2"); shift ;;
    --modules) opts+=(--modules) ;;
    --modules_directory|--create_module_interface) opts+=("$1" "$2"); shift ;;   # C++ modules (docs/notes/modules.md)
    -include) opts+=(-include "$2"); shift ;;   # a forced include (cosmo's normalize.inc, docs/notes/cosmo.md)
    -I?*|-D?*|-U?*|-std=c++*|-std=c89|-std=c99|-std=c11|-std=c17|-std=c18|-std=c23|--freestanding|--eh-runtime|--cuda) opts+=("$1") ;;
    -*) ;;   # other compiler flags (-O2, -Wall, ...) do not apply
    *) src=$1 ;;
  esac
  shift
done
[ -n "$src" ] || { echo "pathb-cc: no input file" >&2; exit 2; }
# The 32-bit x86 target: the front end reads it as EDG's linux_i686 (freestanding: the host's headers are 64-bit), QBE's i386 or i386_regparm3,
# and the assembly is a 32-bit object.
cc32=(); i386opt=()
if [ $i386 = 1 ]; then
  [ "$emitter" = ssa ] || { echo "pathb-cc: --i386 needs the SSA emitter (--emitter=ssa)" >&2; exit 2; }
  dump_opts+=(--target=linux_i686 --freestanding); cc32=(-m32)
  i386opt=(--target=i386); [ $regparm = 0 ] || i386opt=(--target=i386_regparm3)
  [ $m16 = 0 ] || i386opt+=(--m16)
  pic=()
else
  [ $regparm = 0 ] && [ $m16 = 0 ] || { echo "pathb-cc: --regparm and --m16 need --i386" >&2; exit 2; }
fi
[ -n "$out" ] || out=$(basename "${src%.*}").o

tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
n=$(basename "${src%.*}")
# The checks of --asan and --safe-pointers are made on the IR as the program wrote it (stack and heap objects keep their
# scopes): the inliner is off with them unless --ir-opt asks for it.
[ $passes_given = 1 ] || { [ $safe_on = 0 ] && [ $asan_on = 0 ]; } || passes=none
safe=(); [ $safe_on = 0 ] || { safe=(--safe); dump_opts+=(--ir-loc); }
# The IR's (loc ...) lines give the report its source lines, and its (decl)/(scope-end) facts the use after scope (--ir-scopes).
asan=(); [ $asan_on = 0 ] || { asan=(--asan); dump_opts+=(--ir-loc --ir-scopes); }
[ ${#asan[@]} = 0 ] || [ ${#safe[@]} = 0 ] || { echo "pathb-cc: --asan and --safe-pointers both replace malloc; use one" >&2; exit 2; }
tmo() { if [ "$timeout_s" != 0 ] && command -v timeout >/dev/null 2>&1; then timeout -k 5 "$timeout_s" "$@"; else "$@"; fi; }
if [ -n "${PATHB_IR:-}" ]; then cp "$PATHB_IR" "$tmp/$n.ir"   # a given IR file (tests run the emitters without the harness)
else
  [ "$emitter" != ssa ] || dump_opts+=(--ir-noinline)   # the SSA route's inliner honours noinline
  frc=0; tmo "$root/scripts/pathb-dump.rb" --ir ${dump_opts[@]+"${dump_opts[@]}"} ${opts[@]+"${opts[@]}"} "$src" > "$tmp/$n.ir" || frc=$?
  [ $frc != 124 ] || echo "pathb-cc: $src: the front end ran over $timeout_s s (--timeout) and was stopped" >&2
  [ $frc = 0 ] || exit $frc
fi
# -funsigned-char: the IR names plain char "char", which every pass and the emitters read as signed (a load is loadsb, a widening
# sign-extends). EDG has folded the constants and chosen the signedness of the comparisons already; the type is renamed to unsigned_char
# here, outside the quoted names and strings, where `char` is only ever the plain type.
if [ $uchar = 1 ]; then
  ${RUBY:-ruby} -e 'print STDIN.read.gsub(/"(?:[^"\\]|\\.)*"|(?<![\w:.$&%@])char(?!\w)/) { |m| m == "char" ? "unsigned_char" : m }' < "$tmp/$n.ir" > "$tmp/$n.uc.ir"
  mv "$tmp/$n.uc.ir" "$tmp/$n.ir"
fi
# The IR-to-IR passes (scripts/pathb-ir-opt.rb, docs/notes/pathb-ir-passes.md): inline by default; --ir-opt names others (a
# comma-separated list), and none or off turns them off. IR over --ir-opt-max bytes (default 256 MiB) is not optimized. The inliner runs on what an external definition reaches (--prune-unused: a
# host TU of libstdc++ and vulkan.hpp is mostly unused template instances, 129 MB of IR for ggml-vulkan.cpp, 48 MB pruned). A given IR file (PATHB_IR, the
# tests' input) is emitted as it is.
raw=0
if [ -n "$passes" ] && [ "$passes" != none ] && [ "$passes" != off ] && [ -z "${PATHB_IR:-}" ]; then
  size=$(wc -c < "$tmp/$n.ir" | tr -d " ")   # wc, not stat: BSD stat has no -c
  if [ "$size" -gt "$ir_opt_max" ]; then
    echo "pathb-cc: $src: IR is $size bytes, over --ir-opt-max: not optimized" >&2
  else
    irpasses=(); IFS=, read -ra _p <<< "$passes"; for x in "${_p[@]}"; do irpasses+=("--$x"); [ "$x" != inline ] || irpasses=(--prune-unused --strip-leaf-eh "${irpasses[@]}"); done
    # The inlined bodies bracket their slots with scope facts, which the SSA emitter turns into shared stack slots (the checks of
    # --asan and --safe-pointers keep every slot of its own).
    [ "$emitter" != ssa ] || [ $asan_on = 1 ] || [ $safe_on = 1 ] || [ "$passes" = "${passes/inline/}" ] || irpasses+=(--scope-facts)
    # And the EH entries are cut to the bytes the code writes (docs/notes/pathb-ir-passes.md, "--shrink-eh-frames").
    [ "$passes" = "${passes/inline/}" ] || irpasses+=(--shrink-eh-frames)
    cp "$tmp/$n.ir" "$tmp/$n.raw.ir"; raw=1
    if ${RUBY:-ruby} "$root/scripts/pathb-ir-opt.rb" "${irpasses[@]}" "$tmp/$n.ir" > "$tmp/$n.opt.ir" 2> "$tmp/$n.opt.err"; then
      mv "$tmp/$n.opt.ir" "$tmp/$n.ir"
    else
      cp "$tmp/$n.raw.ir" "$tmp/$n.ir"; echo "pathb-cc: $src: the IR passes refused the unit, not optimized" >&2
    fi
  fi
fi
ldopt=(); [ $ld_trap = 0 ] || ldopt=(--long-double=trap)
[ $nofp = 0 ] || ldopt+=(--no-fp)
[ $nounwind = 0 ] || ldopt+=(--no-unwind)
[ $vectorize = 0 ] || ldopt+=(--vectorize)
[ $avx2 = 0 ] || [ $vectorize = 1 ] || { echo "pathb-cc: --avx2 needs --vectorize" >&2; exit 2; }
[ $avx2 = 0 ] || ldopt+=(--avx2)
[ $nofp = 0 ] || trapimp=1
[ $trapchk = 0 ] && { [ $trapimp = 0 ] || [ "$emitter" != ssa ]; } || ldopt+=(--trap-checks)   # the mruby emitter has no such mode: only the flag itself is an error
if [ $nofp = 1 ] || [ $nounwind = 1 ] || [ $trapchk = 1 ] || [ $vectorize = 1 ]; then
  [ "$emitter" = ssa ] || { echo "pathb-cc: --no-fp, --no-unwind, --trap-checks and --vectorize need the SSA emitter (--emitter=ssa)" >&2; exit 2; }
fi
# The mruby emitter only: on Darwin an extern data object is read through the GOT (see pathb-qbe-emit.rb, --extern-data-got).
emitopt=(); { [ "$(uname -s)" = Darwin ] || [ "$(uname -m)" = aarch64 ] || [ "$(uname -m)" = arm64 ]; } && emitopt=(--extern-data-got)
# And the target of the x87 thunks (x86-64 assembly; an arm64 module that needs one is refused): PATHB_X87_TARGET, else the host's.
# pathb-qbe-emit.rb reads its options in a fixed order (--long-double=trap, --extern-data-got, --x87-target=, --safe): see the call below.
emitopt+=(--x87-target="${PATHB_X87_TARGET:-$(uname -m)}")
# The emitter. The SSA route (scripts/pathb-ssa-build) is the default, --safe included (its checks carry the (loc ...)
# locations the reports print); --emitter=mruby selects the mruby pathb-qbe-emit.rb.
case $emitter in ssa|mruby) ;; *) echo "pathb-cc: --emitter (NFCXX_PATHB_EMITTER) must be ssa or mruby, not '$emitter'" >&2; exit 2 ;; esac
rc=0
[ ${#asan[@]} = 0 ] || [ "$emitter" = ssa ] || { echo "pathb-cc: --asan needs the SSA emitter (--emitter=ssa)" >&2; exit 2; }
if [ "$emitter" = ssa ]; then
  tmo "$root/scripts/pathb-ssa-build" --qbe="$qbe" --own-codegen -o "$tmp/$n.s" ${i386opt[@]+"${i386opt[@]}"} ${pic[@]+"${pic[@]}"} ${nopie[@]+"${nopie[@]}"} ${ldopt[@]+"${ldopt[@]}"} ${safe[@]+"${safe[@]}"} ${asan[@]+"${asan[@]}"} "$tmp/$n.ir" 2> "$tmp/$n.emit" || rc=$?
  if [ $rc != 0 ] && [ $rc != 124 ] && [ $rc != 5 ] && [ $raw = 1 ]; then   # the optimized IR is refused: emit the unoptimized one
    echo "pathb-cc: $src: the optimized IR is refused ($(head -1 "$tmp/$n.emit")), using the unoptimized IR" >&2
    cp "$tmp/$n.raw.ir" "$tmp/$n.ir"; rc=0
    tmo "$root/scripts/pathb-ssa-build" --qbe="$qbe" --own-codegen -o "$tmp/$n.s" ${i386opt[@]+"${i386opt[@]}"} ${pic[@]+"${pic[@]}"} ${nopie[@]+"${nopie[@]}"} ${ldopt[@]+"${ldopt[@]}"} ${safe[@]+"${safe[@]}"} ${asan[@]+"${asan[@]}"} "$tmp/$n.ir" 2> "$tmp/$n.emit" || rc=$?
  fi
  if [ $rc != 0 ]; then
    # A function outside the SSA route's subset refuses the unit (no fallback to the mruby emitter; --emitter=mruby
    # selects that emitter explicitly).
    if [ $rc = 124 ]; then echo "pathb-cc: $src: SSA route: ran over $timeout_s s (--timeout) and was stopped" >&2
    else echo "pathb-cc: $src: SSA route: $(head -1 "$tmp/$n.emit")" >&2; fi
    [ -z "$keep" ] || { mkdir -p "$keep"; cp "$tmp/$n.ir" "$keep/"; }
    exit $rc
  fi
fi
if [ "$emitter" = mruby ]; then
  "$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" ${ldopt[@]+"${ldopt[@]}"} ${emitopt[@]+"${emitopt[@]}"} ${safe[@]+"${safe[@]}"} "$tmp/$n.ir" > "$tmp/$n.ssa" 2> "$tmp/$n.emit" || rc=$?
  if [ $rc != 0 ]; then
    echo "pathb-cc: $src: $(head -1 "$tmp/$n.emit")" >&2
    [ -z "$keep" ] || { mkdir -p "$keep"; cp "$tmp/$n.ir" "$keep/"; }
    exit $rc
  fi
  "$qbe" ${qbe_t[@]+"${qbe_t[@]}"} "$tmp/$n.ssa" > "$tmp/$n.s"
  # QBE has no weak linkage: .weak for the IR's (weak) definitions (COMDAT inline and template code)
  # Status 3: the target's assembler has no form for something in the unit (an ifunc or file-scope asm on Apple): refused.
  "$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" --append-weak "$tmp/$n.ssa" "$tmp/$n.s" "$qbe_target" 2> "$tmp/$n.aw" || rc=$?
  if [ $rc != 0 ]; then
    echo "pathb-cc: $src: $(head -1 "$tmp/$n.aw")" >&2
    [ -z "$keep" ] || { mkdir -p "$keep"; cp "$tmp/$n.ir" "$keep/"; }
    exit $rc
  fi
fi
if [ -n "$keep" ]; then mkdir -p "$keep"; cp "$tmp/$n.ir" "$tmp/$n.s" "$keep/"; [ ! -f "$tmp/$n.ssa" ] || cp "$tmp/$n.ssa" "$keep/"; fi
if [ -n "${NFCXX_GCC:-}" ]; then
  as ${asopt[@]+"${asopt[@]}"} -o "$out" "$tmp/$n.s"   # cosmocc does not take assembly input; the QBE output is x86_64 ELF, as gcc-cc does (--cosmo)
else
  asw=(); for x in ${asopt[@]+"${asopt[@]}"}; do asw+=("-Wa,$x"); done
  cc ${cc32[@]+"${cc32[@]}"} -c ${asw[@]+"${asw[@]}"} -o "$out" "$tmp/$n.s"
fi
