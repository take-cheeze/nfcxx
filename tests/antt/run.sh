#!/usr/bin/env bash
# AnTT side of nfcxx (antt/): the project must check with no cache and no hole, the slow kernel (antt-core) must recheck
# what the check wrote, and a project with a wrong proof must be refused. scripts/setup-antt.sh builds the checker; without it
# (build/antt/bin/antt, or antt on PATH) the run is skipped, not failed.
root=$(cd "$(dirname "$0")/../.." && pwd)
antt=$root/build/antt/bin/antt
core=$root/build/antt/bin/antt-core
[ -x "$antt" ] || { antt=$(command -v antt || true); core=$(command -v antt-core || true); }
if [ -z "$antt" ] || [ ! -d "$root/build/antt/lib" ]; then
  echo "SKIP tests/antt: antt is not built (scripts/setup-antt.sh)"
  exit 0
fi
fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

# 1. The project checks from source: no hole, no error, no axiom.
export ANTT_CACHE_DIR=$tmp/cache
if (cd "$root/antt" && "$antt" check src > "$tmp/check.log" 2>&1); then
  echo "ok: antt check src: $(grep -c 'declaration(s) admitted, 0 rejected, 0 with holes' "$tmp/check.log") modules, none rejected or holed"
else
  echo "FAIL tests/antt: antt check src"; cat "$tmp/check.log"; fail=1
fi

# 2. The slow kernel rechecks the core terms of the check, and shows the statement of the theorem it proved.
if [ -n "$core" ]; then
  for name in nfcxx.Poly.valid_sound nfcxx.Poly.commute nfcxx.Poly.hoist nfcxx.Poly.split_spec; do
    if ! "$core" --show "$name" "$ANTT_CACHE_DIR" > "$tmp/core.log" 2>&1 || ! grep -q 'axioms: none' "$tmp/core.log"; then
      echo "FAIL tests/antt: antt-core --show $name"; tail -5 "$tmp/core.log"; fail=1
    fi
  done
  echo "ok: antt-core rechecks valid_sound, commute, hoist and split_spec, no axioms"
fi

# 3. A wrong proof is refused: the claim that a swapped pair is valid, proved by refl.
mkdir -p "$tmp/bad"
cp -r "$root/antt/src" "$tmp/bad/src"
cp "$root/antt/antt-project.json" "$tmp/bad/"
sed -i "s#\"\\.\\./build/antt/lib\"#\"$root/build/antt/lib\"#" "$tmp/bad/antt-project.json"
cat "$root/tests/antt/Bad.antt" >> "$tmp/bad/src/PolyExample.antt"
if (cd "$tmp/bad" && ANTT_CACHE_DIR=$tmp/cache-bad "$antt" check src > "$tmp/bad.log" 2>&1); then
  echo "FAIL tests/antt: a wrong proof was accepted"; fail=1
else
  echo "ok: a wrong proof (a swapped pair claimed valid) is refused"
fi

# 4. The proved validator on the real traces of uopgen (scripts/uopgen/antt_trace.rb): its verdict is stated and proved by
# refl in a generated module, so `antt check` accepts the module only if `valid` gives that verdict. Where the Lean checker
# is built (lean/: lake build nfcxx_ir), `nfcxx_ir poly` must give the same verdict on the same file.
lean=$root/lean/.lake/build/bin/nfcxx_ir
agree=0
for case in ok:valid moved:invalid small:valid; do
  kind=${case%%:*}; want=${case##*:}
  ruby "$root/tests/antt/mktrace.rb" "$kind" "$tmp/$kind.txt" || { echo "FAIL tests/antt: trace $kind"; fail=1; continue; }
  rm -rf "$tmp/tr"; mkdir -p "$tmp/tr"
  cp -r "$root/antt/src" "$tmp/tr/src"
  sed "s#\"\.\./build/antt/lib\"#\"$root/build/antt/lib\"#" "$root/antt/antt-project.json" > "$tmp/tr/antt-project.json"
  ruby "$root/scripts/uopgen/antt_trace.rb" --expect=$want "$tmp/$kind.txt" > "$tmp/tr/src/Trace.antt"
  echo "mod Trace" >> "$tmp/tr/src/Lib.antt"
  if (cd "$tmp/tr" && ANTT_CACHE_DIR=$tmp/cache-tr "$antt" check src > "$tmp/tr.log" 2>&1); then
    echo "ok: antt: the trace '$kind' is $want"
  else
    echo "FAIL tests/antt: the trace '$kind' is not $want for AnTT's valid"; tail -5 "$tmp/tr.log"; fail=1
  fi
  if [ -x "$lean" ]; then
    "$lean" poly "$tmp/$kind.txt" > /dev/null 2>&1 && got=valid || got=invalid
    if [ "$got" = "$want" ]; then agree=$((agree + 1)); else echo "FAIL tests/antt: Lean says $got on '$kind', AnTT says $want"; fail=1; fi
  fi
done
if [ -x "$lean" ]; then echo "ok: Lean and AnTT agree on $agree traces"; else echo "  (lean/.lake/build/bin/nfcxx_ir not built: the Lean side of the comparison is skipped)"; fi
exit $fail
