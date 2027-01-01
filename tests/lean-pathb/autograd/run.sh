#!/usr/bin/env bash
# The proved autograd (lean/Autograd), used as the code that runs.
#
# lake checks the proofs (Lean's kernel) and builds onnx_autograd with Lean's C backend. nfcxx then compiles the same
# definitions, LeanPathB -> lean_lower -> pathb-qbe-emit.rb -> QBE -> cc, twice: as a program, and as a shared library
# (lean-pathb-run.sh -l) that a host without a Lean runtime calls through leanrt_call_string. On every case in cases/
# the three must print the same lines, and those must be the lines in the .want file.
#
# Exit 77 (skip) when lean, lake, or ruby is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 ||
   [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/autograd: need lean, lake, and ruby"
  exit 77
fi
(cd "$root/lean" && lake build Autograd LeanPathB onnx_autograd >/dev/null) || { echo "FAIL: lake build"; exit 1; }
ref="$root/lean/.lake/build/bin/onnx_autograd"

work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-autograd-XXXXXX")
mkdir -p "$work/bundled"
trap 'rm -rf "$work"' EXIT
fail=0

# The theorem is there, and rests on nothing but Lean's own axioms (no sorry).
printf 'import Autograd\n#print axioms Nfcxx.Autograd.backward_correct\n' > "$work/Axioms.lean"
axioms=$(cd "$root/lean" && lake env lean "$work/Axioms.lean" 2>&1)
case "$axioms" in
  *sorryAx*|*error*) echo "FAIL: backward_correct: $axioms"; fail=1 ;;
  *"depends on axioms: [propext, Classical.choice, Quot.sound]"*|*"depends on axioms: [propext, Quot.sound]"*|*"does not depend on any axioms"*) ;;
  *) echo "FAIL: backward_correct depends on unexpected axioms: $axioms"; fail=1 ;;
esac

# The symbolic theorem (Symbolic.lean), the same way.
printf 'import Autograd\n#print axioms Nfcxx.Autograd.backward_correct_sym\n' > "$work/Axioms3.lean"
axioms=$(cd "$root/lean" && lake env lean "$work/Axioms3.lean" 2>&1)
case "$axioms" in
  *sorryAx*|*error*) echo "FAIL: backward_correct_sym: $axioms"; fail=1 ;;
  *"depends on axioms: [propext, Classical.choice, Quot.sound]"*|*"depends on axioms: [propext, Quot.sound]"*|*"does not depend on any axioms"*) ;;
  *) echo "FAIL: backward_correct_sym depends on unexpected axioms: $axioms"; fail=1 ;;
esac

# The compiled sweep is `bwdTR`, by the `@[csimp]` theorem that it equals the `bwd` the proof is about: that theorem
# is checked the same way.
printf 'import Autograd\n#print axioms Nfcxx.Autograd.bwd_eq_bwdTR\n' > "$work/Axioms2.lean"
axioms=$(cd "$root/lean" && lake env lean "$work/Axioms2.lean" 2>&1)
case "$axioms" in
  *sorryAx*|*error*) echo "FAIL: bwd_eq_bwdTR: $axioms"; fail=1 ;;
  *"depends on axioms: [propext, Classical.choice, Quot.sound]"*|*"depends on axioms: [propext, Quot.sound]"*|*"depends on axioms: [propext]"*|*"does not depend on any axioms"*) ;;
  *) echo "FAIL: bwd_eq_bwdTR depends on unexpected axioms: $axioms"; fail=1 ;;
esac

export LEANPATHB_SKIP_LAKE=1
self="$work/onnx_autograd"
lib="$work/libonnx_autograd.so"
if ! QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" -o "$self" "$root/lean/AutogradMain.lean" main \
     >"$work/build.log" 2>&1; then
  cat "$work/build.log"; echo "FAIL: building onnx_autograd with nfcxx"; exit 1
fi
if ! QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" -l "$lib" "$root/lean/AutogradMain.lean" \
     Nfcxx.Autograd.differentiateText >"$work/build.log" 2>&1; then
  cat "$work/build.log"; echo "FAIL: building the autograd library with nfcxx"; exit 1
fi
if ! cc -O1 -o "$work/host" "$here/host.c" "$lib" -Wl,-rpath,"$work" 2>"$work/build.log"; then
  cat "$work/build.log"; echo "FAIL: linking the host program against the library"; exit 1
fi

cd "$here/cases" || exit 1
n=0
for f in *.txt; do
  want=$(cat "${f%.txt}.want")
  a=$("$ref" "$f" 2>&1; echo "exit $?")
  b=$("$self" "$f" 2>&1; echo "exit $?")
  n=$((n + 1))
  if [ "$a" != "$want" ]; then
    echo "FAIL $f: the lake build differs from ${f%.txt}.want"; fail=1
    diff <(printf '%s\n' "$want") <(printf '%s\n' "$a") | head -n 8
  fi
  if [ "$b" != "$a" ]; then
    echo "FAIL $f: the nfcxx build differs from the lake build"; fail=1
    diff <(printf '%s\n' "$a") <(printf '%s\n' "$b") | head -n 8
  fi
  # The library entry gives the same lines after `ok`, or the same reason after `error: `.
  c=$("$work/host" "$f" 2>&1 | tail -n +2)
  case "$want" in
    *"exit 0") exp=$(printf 'ok\n%s' "$(printf '%s\n' "$want" | sed '$d')") ;;
    *) exp=$(printf '%s\n' "$want" | sed '$d' | sed 's/^onnx_autograd: /error: /') ;;
  esac
  if [ "$c" != "$exp" ]; then
    echo "FAIL $f: the library entry differs"; fail=1
    diff <(printf '%s\n' "$exp") <(printf '%s\n' "$c") | head -n 8
  fi
done

# The source bundle (-s): assembly and runtime, built by a plain C compiler with no Lean, Ruby or QBE in reach,
# must give a library that answers like the one built directly.
if ! QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" -s "$work/bundle" "$root/lean/AutogradMain.lean" \
     Nfcxx.Autograd.differentiateText >"$work/build.log" 2>&1 ||
   ! env -i PATH=/usr/bin:/bin sh "$work/bundle/build.sh" "$work/bundled/libonnx_autograd.so" >>"$work/build.log" 2>&1; then
  cat "$work/build.log"; echo "FAIL: building the library from the source bundle"; fail=1
else
  cc -O1 -o "$work/host2" "$here/host.c" "$work/bundled/libonnx_autograd.so" -Wl,-rpath,"$work/bundled"
  if [ "$("$work/host" conv.txt layernorm.txt 2>&1)" != "$("$work/host2" conv.txt layernorm.txt 2>&1)" ]; then
    echo "FAIL: the library built from the source bundle answers differently"; fail=1
  fi
fi

# The portable bundle (-c): the module as C and the runtime without its POSIX-only parts. Built here with the
# host's compiler, with a thread for the call and without one, it must answer every case like the QBE library; a call
# of a runtime function the header does not declare is an error, since on WebAssembly the prototype is the ABI.
all_cases=$(ls *.txt)
want_all=$("$work/host" $all_cases 2>&1)
if ! QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" -c "$work/cbundle" "$root/lean/AutogradMain.lean" \
     Nfcxx.Autograd.differentiateText >"$work/build.log" 2>&1; then
  cat "$work/build.log"; echo "FAIL: writing the portable C bundle"; fail=1
else
  for variant in threads nothreads; do
    flags="-Werror=implicit-function-declaration"
    [ "$variant" = nothreads ] && flags="$flags -DLEANRT_NO_THREADS"
    mkdir -p "$work/c-$variant"
    if ! CFLAGS="$flags" sh "$work/cbundle/build.sh" "$work/c-$variant/libonnx_autograd.so" >"$work/build.log" 2>&1; then
      cat "$work/build.log"; echo "FAIL: building the portable bundle ($variant)"; fail=1; continue
    fi
    cc -O1 -o "$work/host-$variant" "$here/host.c" "$work/c-$variant/libonnx_autograd.so" -Wl,-rpath,"$work/c-$variant"
    if [ "$("$work/host-$variant" $all_cases 2>&1)" != "$want_all" ]; then
      echo "FAIL: the portable build ($variant) answers differently from the QBE build"; fail=1
    fi
  done
  # Depth. Without a thread of its own the call runs on the host's stack, and a WebAssembly host has about a
  # megabyte: the build must do every case, a chain of 3000 nodes and a table of 50000 entries in 256 kB. What it
  # takes: `@[csimp]` replacements honoured by the exporter (List.map as a loop), the adjoints in a list, `bwd`
  # compiled as its proved loop form, and the walks of Text.lean written with accumulators.
  if command -v python3 >/dev/null 2>&1; then
    python3 - "$work" <<'PY'
import sys
lines = ["input x 4 4"]
prev = "x"
for i in range(3000):
    lines.append("node t%d %s %s" % (i, "Tanh" if i % 2 else "Neg", prev))
    prev = "t%d" % i
open(sys.argv[1] + "/deep_chain.txt", "w").write("\n".join(lines + ["output " + prev, ""]))
n = 50000
table = ",".join("-" if i % 7 == 0 else str((i * 7919) % n) for i in range(n))
open(sys.argv[1] + "/deep_table.txt", "w").write("input x %d\nnode t Index:%d|%s x\nnode u Tanh t\noutput u\n" % (n, n, table))
PY
    if [ "$( (ulimit -s 256; "$work/host-nothreads" $all_cases 2>&1) )" != "$want_all" ]; then
      echo "FAIL: the build without threads does not do the cases in a 256 kB stack"; fail=1
    fi
    for f in deep_chain deep_table; do
      if [ "$( (ulimit -s 256; "$work/host-nothreads" "$work/$f.txt" 2>&1) | md5sum)" != "$("$work/host" "$work/$f.txt" 2>&1 | md5sum)" ]; then
        echo "FAIL: $f needs more than a 256 kB stack, or answers differently, in the build without threads"; fail=1
      fi
    done
    [ "$fail" = 0 ] && echo "ok: the build without threads does the cases, 3000 nodes and a 50000-entry table in a 256 kB stack"
    # Size. The work has to grow with the graph, not with its square: lists that were appended to, searched and
    # indexed once a node made a chain of 20000 nodes take 85 s. It takes a fraction of a second now (arrays for the
    # parser's state and the adjoints, the emitted code consed and reversed once); the bound leaves room for a slow
    # machine and still fails on anything quadratic.
    python3 - "$work" <<'PY'
import sys
lines = ["input x 4 8", "input b 8"]
prev = skip = "x"
for i in range(20000):
    op = ["Tanh", "Add", "Mul", "Sigmoid", "Sub"][i % 5]
    if op in ("Add", "Mul", "Sub"):
        lines.append("node r%d %s %s %s" % (i, op, prev, "b" if i % 2 else skip))
    else:
        lines.append("node r%d %s %s" % (i, op, prev))
    prev = "r%d" % i
    if i % 50 == 0:
        skip = prev
open(sys.argv[1] + "/big_graph.txt", "w").write("\n".join(lines + ["output " + prev, ""]))
PY
    t0=$(date +%s)
    big=$("$work/host" "$work/big_graph.txt" 2>&1 | sed -n 2p)
    t1=$(date +%s)
    if [ "$big" != ok ] || [ $((t1 - t0)) -gt 20 ]; then
      echo "FAIL: a graph of 20000 nodes took $((t1 - t0)) s (answer: $big); the bound is 20 s"; fail=1
    else
      echo "ok: a graph of 20000 nodes with broadcasts and skip connections in $((t1 - t0)) s"
    fi
  fi
  # Windows, when a cross compiler is here: the bundle has to compile and link to a DLL that needs the system only.
  if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    if ! CC=x86_64-w64-mingw32-gcc CFLAGS="-Werror=implicit-function-declaration" \
         sh "$work/cbundle/build.sh" "$work/onnx_autograd.dll" >"$work/build.log" 2>&1; then
      tail -n 20 "$work/build.log"; echo "FAIL: cross-building the portable bundle for Windows"; fail=1
    elif x86_64-w64-mingw32-objdump -p "$work/onnx_autograd.dll" | grep "DLL Name" | grep -qiv "kernel32\|msvcrt\|api-ms-win\|ucrtbase"; then
      x86_64-w64-mingw32-objdump -p "$work/onnx_autograd.dll" | grep "DLL Name"
      echo "FAIL: the Windows DLL needs more than the system's own libraries"; fail=1
    else
      echo "ok: the portable bundle cross-builds to a Windows DLL that needs the system's libraries only (not run)"
    fi
  fi
  # WebAssembly, when a WASI SDK and node are here: 32-bit pointers and longs, no threads, and every call checked
  # against its callee's type. The program text goes in as an argument (host_arg.c).
  if [ -n "${WASI_SDK_PATH:-}" ] && [ -x "$WASI_SDK_PATH/bin/clang" ] && command -v node >/dev/null 2>&1; then
    wcc="$WASI_SDK_PATH/bin/clang --target=wasm32-wasip1 -std=c99 -DLEANRT_PORTABLE -DLEANRT_NO_THREADS"
    wcc="$wcc -D_WASI_EMULATED_PROCESS_CLOCKS -mllvm -wasm-enable-sjlj -I$work/cbundle/tests/lean-pathb/runtime"
    if ! { $wcc -O1 -c -o "$work/w-module.o" "$work/cbundle/module.c" &&
           $wcc -O2 -c -o "$work/w-leanrt.o" "$work/cbundle/tests/lean-pathb/runtime/leanrt.c" &&
           $wcc -O1 -o "$work/autograd.wasm" "$here/host_arg.c" "$work/w-module.o" "$work/w-leanrt.o" -lsetjmp \
             -lwasi-emulated-process-clocks -Wl,-z,stack-size=8388608; } >"$work/build.log" 2>&1; then
      tail -n 20 "$work/build.log"; echo "FAIL: building the portable bundle for wasm32"; fail=1
    else
      wbad=0
      for f in $all_cases; do
        w=$(node --no-warnings "$here/wasi_run.mjs" "$work/autograd.wasm" "$(cat "$f")" 2>&1)
        [ "$(printf '== %s\n%s' "$f" "$w")" = "$("$work/host" "$f" 2>&1)" ] || { wbad=$((wbad + 1)); echo "FAIL $f: wasm32 answers differently"; }
      done
      [ "$wbad" = 0 ] && echo "ok: the portable bundle built for wasm32 answers every case like the QBE build" || fail=1
    fi
  fi
fi

# One host process, many calls: the runtime's state carries over from call to call.
many=$("$work/host" mlp.txt fanout.txt mlp.txt err_op.txt mlp.txt 2>&1 | grep -c '^ok$')
[ "$many" = 4 ] || { echo "FAIL: five calls in one host process gave $many results, want 4"; fail=1; }

# Under the driver a String -> String entry takes the first command-line argument.
d=$(QBE="$qbe" bash "$root/scripts/lean-pathb-run.sh" "$root/lean/AutogradMain.lean" \
      Nfcxx.Autograd.differentiateText "$(cat input_is_output.txt)" 2>&1)
case "$d" in
  *"seed grad_seed 4 4"*"grad a grad_seed"*) ;;
  *) echo "FAIL: String -> String entry under the driver printed: $d"; fail=1 ;;
esac

if [ "$fail" -ne 0 ]; then
  echo "lean-pathb/autograd: FAILED"
  exit 1
fi
echo "lean-pathb/autograd: backward_correct checks; $n cases agree between lake, the nfcxx program and the nfcxx library"
