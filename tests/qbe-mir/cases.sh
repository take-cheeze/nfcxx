#!/usr/bin/env bash
# Path B's C++ through qbemir, in process: each tests/cases/*.cpp is built by nfcxx (NFCXX_PATH=b, its IR kept with
# PATHB_KEEP), the IR turned into QBE IL by scripts/pathb-ssa-build --il, and the IL run by qbemir-run with libstdc++,
# libatomic and Path B's support library loaded; the exit code is compared with `// EXPECT: N`.
#   QBE_MIR_FLAGS   extra qbemir-run flags (e.g. --eh-terminate, -O0, --eager)
#   QBE_MIR_KEEP    a directory to keep each case's files in (default: a temporary one)
# Outcomes: ok; refused (qbemir says the IL uses something it does not support); throws (with --eh-terminate: the
# program throws, and the exception reaching MIR's code ended it, as that mode documents); FAIL (anything else).
# Needs scripts/setup-qbe-mir.sh and a Path B build of nfcxx. Exit status 1 when any case FAILs.
cd "$(dirname "$0")/../.."
run=build/qbe-mir/qbemir-run
[ -x "$run" ] || { echo "qbe-mir: run scripts/setup-qbe-mir.sh first" >&2; exit 2; }
out=${QBE_MIR_KEEP:-$(mktemp -d)}
[ -n "${QBE_MIR_KEEP:-}" ] || trap 'rm -rf "$out"' EXIT
mkdir -p "$out"
ok=0 refused=0 throws=0 failed=0 skipped=0
for f in tests/cases/*.cpp; do
  n=$(basename "$f" .cpp) d=$out/$n
  rm -rf "$d"; mkdir -p "$d"
  if [ -n "$(sed -n 's,^// PATHB-SKIP: *\(.*\),\1,p' "$f" | head -1)" ]; then skipped=$((skipped+1)); continue; fi
  want=$(sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "$f" | head -1)
  flags=$(sed -n 's,^// NFCXX-FLAGS: *,,p' "$f" | head -1)
  # shellcheck disable=SC2086
  if ! PATHB_KEEP=$d NFCXX_PATH=b ./nfcxx $flags "$f" -o "$d/native" >"$d/err" 2>&1; then
    echo "FAIL (nfcxx) $n"; failed=$((failed+1)); continue
  fi
  ssas=()
  for ir in "$d"/*.ir; do
    if ! scripts/pathb-ssa-build --il="${ir%.ir}.ssa" -o /dev/null "$ir" >>"$d/err" 2>&1; then
      echo "FAIL (pathb-ssa-build) $n"; failed=$((failed+1)); continue 2
    fi
    ssas+=("${ir%.ir}.ssa")
  done
  # shellcheck disable=SC2086
  (cd "$d" && timeout 60 "$OLDPWD/$run" ${QBE_MIR_FLAGS:-} -l libstdc++.so.6 -l libatomic.so.1 \
     -l "$OLDPWD/build/qbe-mir/libnfcxxld.so" "${ssas[@]}" >"$d/out" 2>"$d/qerr"); got=$?
  if grep -q 'not supported' "$d/qerr"; then echo "refused $n: $(head -1 "$d/qerr" | sed 's,.*\.ssa: ,,')"; refused=$((refused+1))
  elif [ $((got & 255)) -eq $((want & 255)) ]; then echo "ok   $n"; ok=$((ok+1))
  elif grep -q 'terminate called after throwing' "$d/qerr"; then echo "throws $n"; throws=$((throws+1))
  else echo "FAIL $n: want $want got $got: $(head -1 "$d/qerr")"; failed=$((failed+1)); fi
done
echo "qbe-mir cases: $ok ok, $refused refused, $throws throws, $failed failed, $skipped skipped (PATHB-SKIP)"
[ "$failed" -eq 0 ]
