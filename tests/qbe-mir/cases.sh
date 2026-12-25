#!/usr/bin/env bash
# Path B's C++ through qbemir, in process: each tests/cases/*.cpp and tests/qbe-mir/cases/*.cpp is built by nfcxx (NFCXX_PATH=b, its IR kept with
# PATHB_KEEP), the IR turned into QBE IL by scripts/pathb-ssa-build --il, and the IL run by qbemir-run with libstdc++,
# libatomic and Path B's support library loaded; the exit code is compared with `// EXPECT: N`. tests/c/inline_asm_*.c
# too (C through Path B): their asm helpers are assembled and loaded by qbemir (docs/notes/qbe-mir.md, "Inline asm"), and
# tests/c/builtin_frame*.c, builtin_extract_return_addr.c, global_register_sp.c (its "Frame and return addresses"; built
# with NFCXX_QBEMIR defined: a function's address in qbemir is its thunk, which they check differently).
#   QBE_MIR_FLAGS   extra qbemir-run flags (e.g. -O0, --eager)
#   QBE_MIR_KEEP    a directory to keep each case's files in (default: a temporary one)
# Outcomes: ok; refused (qbemir says the IL uses something it does not support); FAIL (anything else).
# Needs scripts/setup-qbe-mir.sh and a Path B build of nfcxx. Exit status 1 when any case FAILs.
# QBEMIR_ARCH (tests/qbe-mir/arch.sh): Path B makes x86-64 IL (its types' sizes, va_list, long double), which another
# target runs only where those agree; aarch64's is made for QBE's arm64 (arch.sh's qmpb). The cases with x86 asm
# (inline_asm_*.c, asm_cfi_eh.cpp, global_register_sp.c), intrinsics (qbe_vector_intrinsics, x86_target_lzcnt_tzcnt) or
# __builtin_cpu_supports (cpu_supports) are x86-64's only.
cd "$(dirname "$0")/../.."
root=$PWD
. tests/qbe-mir/arch.sh
run=$qmdir/qbemir-run
[ -x "$run" ] || { echo "qbe-mir: run scripts/setup-qbe-mir.sh first" >&2; exit 2; }
asm=(tests/c/inline_asm_*.c)
[ "$qmarch" = x86_64 ] || asm=()
xonly=0
cxxlib=(-l libstdc++.so.6 -l libatomic.so.1)
[ "$qmos" != Darwin ] || cxxlib=(-l /usr/lib/libc++.1.dylib)
out=${QBE_MIR_KEEP:-$(mktemp -d)}
[ -n "${QBE_MIR_KEEP:-}" ] || trap 'rm -rf "$out"' EXIT
mkdir -p "$out"
ok=0 refused=0 failed=0 skipped=0
for f in tests/cases/*.cpp tests/qbe-mir/cases/*.cpp ${asm[@]+"${asm[@]}"} tests/c/builtin_frame*.c \
         tests/c/builtin_extract_return_addr.c tests/c/global_register_sp.c; do
  [ "$qmarch" = x86_64 ] || [ "$f" != tests/qbe-mir/cases/asm_cfi_eh.cpp ] || continue
  n=$(basename "$f") n=${n%.*} d=$out/$n
  rm -rf "$d"; mkdir -p "$d"
  if [ -n "$(sed -n 's,^// PATHB-SKIP: *\(.*\),\1,p' "$f" | head -1)" ]; then skipped=$((skipped+1)); continue; fi
  case $qmarch:$n in x86_64:*) ;; *:cpu_supports|*:qbe_vector_intrinsics|*:x86_target_lzcnt_tzcnt|*:global_register_sp) xonly=$((xonly+1)); continue ;; esac
  # (it checks libstdc++'s messages: macOS has libc++)
  [ "$qmos:$n" != Darwin:eh_libstdcxx_throw ] || { skipped=$((skipped+1)); continue; }
  want=$(sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "$f" | head -1)
  flags=$(sed -n 's,^// NFCXX-FLAGS: *,,p' "$f" | head -1)
  # shellcheck disable=SC2086
  if ! env "${qmpb[@]:0:4}" PATHB_KEEP="$d" NFCXX_PATH=b ./nfcxx -DNFCXX_QBEMIR=1 $flags "$f" -o "$d/native" >"$d/err" 2>&1; then
    echo "FAIL (nfcxx) $n"; failed=$((failed+1)); continue
  fi
  ssas=()
  for ir in "$d"/*.ir; do
    if ! env "${qmpb[@]}" scripts/pathb-ssa-build --il="${ir%.ir}.ssa" ${qmil[@]+"${qmil[@]}"} -o /dev/null "$ir" >>"$d/err" 2>&1; then
      echo "FAIL (pathb-ssa-build) $n"; failed=$((failed+1)); continue 2
    fi
    ssas+=("${ir%.ir}.ssa")
  done
  vh=()   # the unit's GNU vector helpers (docs/notes/pathb-vectors.md), which a native build joins to the object
  if [ -s "$d/vh.cc" ]; then
    ${CXX:-g++} -O2 -w -fPIC -shared '-Dvisibility(x)=visibility("default")' -o "$d/libvh.so" "$d/vh.cc" 2>>"$d/err" && vh=(-l "$d/libvh.so")
  fi
  # shellcheck disable=SC2086
  (cd "$d" && timeout 60 ${qmexec[@]+"${qmexec[@]}"} "$run" ${QBE_MIR_FLAGS:-} "${cxxlib[@]}" \
     -l "$qmdir/libnfcxxld.so" ${vh[@]+"${vh[@]}"} "${ssas[@]}" >"$d/out" 2>"$d/qerr"); got=$?
  if grep -q 'not supported' "$d/qerr"; then echo "refused $n: $(head -1 "$d/qerr" | sed 's,.*\.ssa: ,,')"; refused=$((refused+1))
  elif [ $((got & 255)) -eq $((want & 255)) ]; then echo "ok   $n"; ok=$((ok+1))
  else echo "FAIL $n: want $want got $got: $(head -1 "$d/qerr")"; failed=$((failed+1)); fi
done
echo "qbe-mir cases: $ok ok, $refused refused, $failed failed, $skipped skipped (PATHB-SKIP$([ "$qmos" != Darwin ] || echo ", libstdc++ only"))$([ "$qmarch" = x86_64 ] || echo ", $xonly x86-only")"
[ "$failed" -eq 0 ]
