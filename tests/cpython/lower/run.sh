#!/usr/bin/env bash
# The CPython frontend end to end: tools/cpython/pycc compiles each program, and the Python modules it imports, to an
# executable (cpy_lower to Path B IR, scripts/pathb-qbe-emit.rb, QBE, the runtime in tests/cpython/runtime and libpython).
# Two kinds of program:
#   lower/*.py          the printed `result` global (one line) and the exit status (0) must equal the reference's: python3
#                       runs the same source and prints its `result`.
#   lower/rterr/*.py    a run-time error: the exit status (1) and the last line of the reference's stderr (the exception
#                       line, e.g. "ZeroDivisionError: ...") must appear in the program's stderr.
# The np_* programs import numpy: numpy's Python modules are compiled too, and its extension modules are CPython's.
# The programs run with PYC_STRICT=1: a Python module that was not compiled in is not found, so every module they run is
# compiled. lower/interp_*.py import a module that pycc cannot see they need (importlib.import_module of a name made at
# run time): they run without it, and that module runs on the interpreter.
#
#   PYTHON=python3 MRB=/path/to/mruby tests/cpython/lower/run.sh [NAME...]
# The emitter runs under mruby: MRB names the mruby interpreter (scripts/mrb.rb builds one when MRB is unset). Exit 77
# (skip) when PYTHON is not a CPython 3.13. NAMEs (e.g. class_def, rterr/arity) select programs.
set -u
shopt -s nullglob
root=$(cd "$(dirname "$0")/../../.." && pwd)
dir=$root/tests/cpython
src=$root/tools/cpython
work=${TMPDIR:-/tmp}/cpython-lower.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
# compiled modules are kept between runs here (pycc's WORKDIR)
cache=${PYCC_CACHE:-$root/build/pycc}
mkdir -p "$cache"

PY=${PYTHON:-python3}
if ! "$PY" -c 'import sys; sys.exit(0 if sys.version_info[:2] == (3, 13) else 1)' 2>/dev/null; then
  echo "cpython-lower: skipped (PYTHON must be CPython 3.13)"
  exit 77
fi
export PY
# lower/np_*.py and lower/rterr/np_*.py use numpy: the reference needs it, so they are skipped without it.
have_np=1
"$PY" -c 'import numpy' 2>/dev/null || { have_np=0; echo "cpython-lower: numpy is not installed for $PY; np_* programs skipped"; }
c++ -std=c++17 -Wall -Wextra -o "$work/lower" "$src/cpy_marshal.cpp" "$src/cpy_lower.cpp" "$src/cpy_lower_main.cpp" || exit 1

want_prog() {
  local key=$1
  [ ${#only[@]} -eq 0 ] && return 0
  local o
  for o in "${only[@]}"; do [ "$o" = "$key" ] && return 0; done
  return 1
}
only=("$@")

# build PY NAME: the program's binary in $work/NAME.bin, or a failure message on stdout (status 1).
build() {
  "$src/pycc" -w "$cache" -o "$work/$2.bin" "$1" 2> "$work/$2.err" || { echo "pycc: $(tail -3 "$work/$2.err")"; return 1; }
}

fail=0
n=0
for py in "$dir"/lower/*.py; do
  base=$(basename "$py" .py)
  want_prog "$base" || continue
  case $base in np_*) [ "$have_np" -eq 1 ] || continue ;; esac
  if ! msg=$(build "$py" "$base"); then echo "FAIL $base: $msg"; fail=1; continue; fi
  strict=1
  case $base in interp_*) strict=0 ;; esac
  got=$(PYC_STRICT=$strict "$work/$base.bin" 2>&1); gs=$?
  want=$("$PY" -c 'import runpy, sys; print(runpy.run_path(sys.argv[1])["result"])' "$py" 2>&1); ws=$?
  if [ "$got" != "$want" ] || [ "$gs" -ne "$ws" ]; then
    echo "FAIL $base: got [$got] (status $gs), python3 says [$want] (status $ws)"
    fail=1
    continue
  fi
  n=$((n + 1))
done

# lower/rterr/*.py must fail at run time with exit 1 and the exception line that python3 prints last.
for py in "$dir"/lower/rterr/*.py; do
  base=$(basename "$py" .py)
  want_prog "rterr/$base" || continue
  case $base in np_*) [ "$have_np" -eq 1 ] || continue ;; esac
  if ! msg=$(build "$py" "rterr_$base"); then echo "FAIL rterr/$base: $msg"; fail=1; continue; fi
  got=$(PYC_STRICT=1 "$work/rterr_$base.bin" 2>&1); gs=$?
  want=$("$PY" "$py" 2>&1 | tail -1)
  if [ "$gs" -ne 1 ] || [ -z "$want" ] || [ "${got#*"$want"}" = "$got" ]; then
    echo "FAIL rterr/$base: expected exit 1 with '$want', got exit $gs: '$got'"
    fail=1
    continue
  fi
  n=$((n + 1))
done

pyc() {
  "$PY" -c 'import py_compile, sys; py_compile.compile(sys.argv[1], cfile=sys.argv[2], doraise=True)' "$1" "$2"
}
# The header: a .pyc of another version (the magic number of CPython 3.12 here) and a hash-based .pyc are refused (exit 3).
mkdir -p "$work/header"
pyc "$dir/lower/arith.py" "$work/header/arith.pyc" || { echo "FAIL header: python3 refused the source"; fail=1; }
"$PY" -c 'import sys; d = bytearray(open(sys.argv[1], "rb").read()); d[0:4] = b"\xcb\x0d\x0d\x0a"; open(sys.argv[2], "wb").write(d)' \
  "$work/header/arith.pyc" "$work/header/magic312.pyc" || fail=1
"$PY" -c 'import py_compile, sys; py_compile.compile(sys.argv[1], cfile=sys.argv[2], doraise=True, invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)' \
  "$dir/lower/arith.py" "$work/header/hash.pyc" || fail=1
for bad in magic312 hash; do
  "$work/lower" "$work/header/$bad.pyc" > "$work/header/$bad.ir" 2> "$work/header/$bad.err"
  status=$?
  if [ "$status" -ne 3 ] || [ -s "$work/header/$bad.ir" ] || ! grep -q '^refused: ' "$work/header/$bad.err"; then
    echo "FAIL header/$bad: expected a refusal (exit 3), got exit $status: $(cat "$work/header/$bad.err")"
    fail=1
  fi
done

if [ "$fail" -ne 0 ]; then
  echo "cpython-lower: FAILED"
  exit 1
fi
echo "cpython-lower: $n programs match python3 (and the bad headers are refused)"
