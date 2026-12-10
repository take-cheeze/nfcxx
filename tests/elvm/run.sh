#!/usr/bin/env bash
# ELVM target (docs/notes/elvm.md): each tests/elvm/*.cpp and *.c is built by scripts/elvm-build.rb into ELVM's EIR and
# run. Markers (comment lines at the top of a test):
#   // EXPECT: N         main's result (or exit's argument): the program runs with --print-exit and must end with "exit N"
#   // OUT: TEXT         a line the program prints, in order (all of its output before "exit N")
#   // IN: TEXT          a line given on its standard input
#   // EXPECT-TRAP: K    the program must stop with "trap: K"
#   // REFUSE: TEXT      the emitter must refuse the program with TEXT in its message (exit status 3)
# The EIR runs on tools/eir-run (built into build/elvm/eir-run), or on ELVM's own interpreter with ELVM_ELI=path/to/eli.
# ELVM_ELC=path/to/elc with ELVM_TARGET=c also translates each program to C with ELVM's elc, compiles it with cc and
# checks that it prints the same.
# ELVM_SUITES="tests/cases tests/wasm" adds the // EXPECT: N programs of those directories (main's result modulo 256);
# a program the emitter refuses is counted as refused, not failed (floating point, missing functions), and so is one that
# throws (it stops with "trap: exception": no unwinding yet) or needs driver flags (// NFCXX-FLAGS:), which are skipped.
# Skipped, not failed, without the Path B harness (scripts/setup-pathb.sh) or a C compiler.
cd "$(dirname "$0")/../.."
root=$PWD
[ -x build/pathb/cmake/bin/cpfe ] || { echo "SKIP tests/elvm: no Path B harness (scripts/setup-pathb.sh)"; exit 0; }
cc=${CC:-cc}
command -v "$cc" > /dev/null || { echo "SKIP tests/elvm: no C compiler"; exit 0; }
mkdir -p build/elvm
run=build/elvm/eir-run
if [ ! -x "$run" ] || [ tools/eir-run/eir-run.c -nt "$run" ]; then
  "$cc" -O2 -o "$run" tools/eir-run/eir-run.c || { echo "FAIL tests/elvm: building eir-run"; exit 1; }
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0; refused=0

# run EIR file $1 with stdin $2, output to stdout
run_eir() {
  if [ -n "${ELVM_ELI:-}" ]; then "$ELVM_ELI" "$1" < "$2"
  else "$run" --steps "${ELVM_STEPS:-4000000000}" "$1" < "$2"
  fi
}

check() {  # file
  local f=$1 n; n=$(basename "$f"); n=${n%.*}
  local want trap refuse
  want=$(sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "$f" | head -1)
  trap=$(sed -n 's,^// EXPECT-TRAP: *,,p' "$f" | head -1)
  refuse=$(sed -n 's,^// REFUSE: *,,p' "$f" | head -1)
  sed -n 's,^// IN: \{0\,1\},,p' "$f" > "$tmp/$n.in"
  if ! scripts/elvm-build.rb --print-exit "$f" -o "$tmp/$n.eir" 2> "$tmp/$n.err"; then
    if [ -n "$refuse" ] && grep -qF "$refuse" "$tmp/$n.err"; then pass=$((pass + 1)); return; fi
    echo "FAIL $f: build"; sed 's/^/  /' "$tmp/$n.err" | head -5; fail=$((fail + 1)); return
  fi
  if [ -n "$refuse" ]; then echo "FAIL $f: not refused"; fail=$((fail + 1)); return; fi
  run_eir "$tmp/$n.eir" "$tmp/$n.in" > "$tmp/$n.out" 2> "$tmp/$n.rerr"
  { sed -n 's,^// OUT: \{0\,1\},,p' "$f"
    if [ -n "$trap" ]; then echo "trap: $trap"; else echo "exit $want"; fi; } > "$tmp/$n.want"
  if [ -n "$trap" ]; then
    # only the last line matters for a trap; the lines before it are the program's own
    if [ "$(tail -1 "$tmp/$n.out")" = "trap: $trap" ]; then pass=$((pass + 1)); else
      echo "FAIL $f: want trap $trap, got: $(tail -1 "$tmp/$n.out") $(cat "$tmp/$n.rerr")"; fail=$((fail + 1)); fi
    return
  fi
  if ! cmp -s "$tmp/$n.out" "$tmp/$n.want"; then
    echo "FAIL $f"; diff "$tmp/$n.want" "$tmp/$n.out" | head -10 | sed 's/^/  /'; head -3 "$tmp/$n.rerr" | sed 's/^/  /'
    fail=$((fail + 1)); return
  fi
  if [ -n "${ELVM_ELC:-}" ] && [ "${ELVM_TARGET:-}" = c ]; then
    if ! "$ELVM_ELC" -c "$tmp/$n.eir" > "$tmp/$n.elvm.c" || ! "$cc" -O1 -w -o "$tmp/$n.elvm" "$tmp/$n.elvm.c" ||
       ! "$tmp/$n.elvm" < "$tmp/$n.in" > "$tmp/$n.elvm.out" || ! cmp -s "$tmp/$n.elvm.out" "$tmp/$n.want"; then
      echo "FAIL $f: through elc -c"; fail=$((fail + 1)); return
    fi
  fi
  pass=$((pass + 1))
}

for f in tests/elvm/*.cpp tests/elvm/*.c; do check "$f"; done

# other suites: main's result only
for d in ${ELVM_SUITES:-}; do
  for f in "$d"/*.cpp; do
    want=$(sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "$f" | head -1)
    [ -n "$want" ] || continue
    grep -q '^// NFCXX-FLAGS:' "$f" && { echo "skip $f (driver flags)"; continue; }
    if ! scripts/elvm-build.rb --print-exit "$f" -o "$tmp/s.eir" 2> "$tmp/s.err"; then
      if grep -q "refused" "$tmp/s.err"; then refused=$((refused + 1)); echo "refused $f: $(grep -m1 refused "$tmp/s.err")"
      else echo "FAIL $f: build"; head -3 "$tmp/s.err" | sed 's/^/  /'; fail=$((fail + 1)); fi
      continue
    fi
    got=$(run_eir "$tmp/s.eir" /dev/null 2>&1 | tr -d '\000' | tail -1)
    got=${got#exit }
    if [ "$got" = "trap: exception" ]; then refused=$((refused + 1)); echo "refused $f: throws (no unwinding)"; continue; fi
    if [[ "$got" =~ ^-?[0-9]+$ ]] && [ $(( (got % 256 + 256) % 256 )) = $(( (want % 256 + 256) % 256 )) ]; then
      pass=$((pass + 1))
    else
      echo "FAIL $f: want $want, got $got"; fail=$((fail + 1))
    fi
  done
done
echo "tests/elvm: $pass passed, $fail failed, $refused refused"
[ "$fail" = 0 ]
