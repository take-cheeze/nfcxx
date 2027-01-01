#!/usr/bin/env bash
# End-to-end proof checking & execution test:
# Verifies all theorems/proofs in Proofs.lean via Lean, lowers each proof-carrying
# entry through LeanPathB -> lean_lower -> pathb-qbe-emit.rb -> QBE -> cc, and checks
# outputs against Lean's own evaluation.
# Exit 77 (skip) when lean, lake, or ruby is not available.
set -u
src="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$src/../../.." && pwd)"
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/proofs: need lean, lake, and ruby"
  exit 77
fi
(cd "$root/lean" && lake build NfcxxIR LeanPathB >/dev/null) || { echo "FAIL: lake build"; exit 1; }
export LEANPATHB_SKIP_LAKE=1

resdir=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-proofs-XXXXXX")
trap 'rm -rf "$resdir"' EXIT
pids=()
entries=()

check_entry() {
  local entry=$1 want=$2
  entries+=("$entry")
  (
    local got
    if ! got=$(QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" "$src/Proofs.lean" "$entry" 2>&1); then
      echo "FAIL $entry: $got" > "$resdir/$entry.fail"; exit 0
    fi
    if [ "$got" != "$want" ]; then
      echo "FAIL $entry: got [$got], want [$want]" > "$resdir/$entry.fail"; exit 0
    fi
    : > "$resdir/$entry.ok"
  ) &
  pids+=($!)
}

check_entry runDecComb 1169
check_entry runQuant 117
check_entry runQuot 22
check_entry runIntCmp 352644
check_entry runFinDiv 218
check_entry runOptSubEq 13
check_entry runArrSwap 40
check_entry runCharNat 187
check_entry runNatBit 7206
check_entry runProdListEq 21
check_entry runUInt 21400
check_entry runJitIntSelfhost 32
check_entry runParseRoundtrip 1
check_entry runDecodeSelfhost 1113
check_entry runSemSelfhost 42
check_entry runJitTypedSelfhost 1
check_entry runSpecSelfhost 4
check_entry runEncodeSelfhost 1
check_entry runHashMapSelfhost 44
check_entry runNameHashSelfhost 42
check_entry runArrStrSelfhost 21
check_entry runHashIterSelfhost 32
check_entry runStateMSelfhost 46
check_entry runHeadBang 22
check_entry runListIndex 277
check_entry runStrPos 5114667
check_entry runLamAppend 242012
check_entry runIntEdges 2489662094
check_entry runTables 1375350
check_entry runGenericMonad 26181639725
check_entry runAppendInst 215419123491
check_entry runRepr 221055061
check_entry runListIndexPanic "PANIC at List.get!Internal Init.GetElem:333:18: invalid index
3"
check_entry runHeadPanic "PANIC at List.head! Init.Data.List.BasicAux:80:12: empty list
PANIC at List.head! Init.Data.List.BasicAux:80:12: empty list
5"

for p in "${pids[@]}"; do wait "$p"; done
fail=0
n=0
for entry in "${entries[@]}"; do
  if [ -f "$resdir/$entry.fail" ]; then
    cat "$resdir/$entry.fail"
    fail=1
  elif [ -f "$resdir/$entry.ok" ]; then
    n=$((n + 1))
  else
    echo "FAIL $entry: missing result"
    fail=1
  fi
done

if [ "$fail" -ne 0 ]; then
  echo "lean-pathb/proofs: FAILED"
  exit 1
fi
echo "lean-pathb/proofs: $n proof-carrying programs verified and matched"
