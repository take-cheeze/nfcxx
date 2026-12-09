#!/usr/bin/env bash
# OCaml 4.14 or OxCaml bytecode -> Path B IR -> QBE (tools/ocamlbc, docs/notes/ocaml-pathb.md), end to end.
#
# Each progs/*.ml is compiled by ocamlc and run two ways: by ocamlrun (the reference) and as the native executable
# that scripts/ocaml-build.sh makes from the same bytecode. Standard output, standard error and the exit status must
# be equal. A program reads progs/NAME.stdin when it exists; a first line `(* FLAGS: ... *)` gives ocamlc's options.
# Then the driver route: `nfcxx` builds multi/ (two units and an interface) and refuses what it does not take.
#   tests/ocamlbc/run.sh [NAME ...]
# OCAMLC picks the compiler (OxCaml's adds progs-ox/*.ml). Exit 77 (skip) without ocamlc 4.14 or OxCaml.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
dir=$root/tests/ocamlbc
OCAMLC=${OCAMLC:-ocamlc}
if ! command -v "$OCAMLC" >/dev/null || ! "$OCAMLC" -version | grep -q '^4\.14\.\|+ox'; then
  echo "ocamlbc: skipped (needs ocamlc 4.14, apt install ocaml-nox, or OxCaml's ocamlc in OCAMLC)"
  exit 77
fi
export OCAMLC
# The reference interpreter of the same flavor: the ocamlrun next to ocamlc.
OCAMLRUN=$(dirname "$(command -v "$OCAMLC")")/ocamlrun
[ -x "$OCAMLRUN" ] || OCAMLRUN=ocamlrun
producer=ocaml-4.14-bytecode
"$OCAMLC" -version | grep -q '+ox' && producer=oxcaml-bytecode
progdirs=("$dir/progs")
[ "$producer" = oxcaml-bytecode ] && progdirs+=("$dir/progs-ox")
[ -x "$root/build/qbe/qbe" ] || "$root/scripts/setup-qbe.sh" >/dev/null || exit 1
work=$(mktemp -d "${TMPDIR:-/tmp}/ocamlbc.XXXXXX")
trap 'rm -rf "$work"' EXIT

if [ $# -gt 0 ]; then names=("$@"); else
  names=()
  for d in "${progdirs[@]}"; do for f in "$d"/*.ml; do names+=("${f#"$dir"/}"); done; done
fi
fail=0
n=0
for name in "${names[@]}"; do
  case $name in */*) rel=${name%.ml} ;; *) rel=progs/$name ;; esac
  name=$(basename "$rel")
  ml=$dir/$rel.ml
  cp "$ml" "$work/$name.ml"
  flags=$(sed -n '1s/^(\* FLAGS: \(.*\) \*)$/\1/p' "$ml")
  # shellcheck disable=SC2086
  (cd "$work" && "$OCAMLC" $flags -o "$name.byte" "$name.ml") || { echo "FAIL $name: ocamlc"; fail=1; continue; }
  if ! "$root/scripts/ocaml-build.sh" "$work/$name.byte" -o "$work/$name" 2> "$work/$name.build"; then
    echo "FAIL $name: build: $(tail -3 "$work/$name.build")"; fail=1; continue
  fi
  input=/dev/null
  [ -f "$dir/$rel.stdin" ] && input=$dir/$rel.stdin
  (cd "$work" && "$OCAMLRUN" "./$name.byte" a b < "$input" > "$name.want.out" 2> "$name.want.err"); wst=$?
  (cd "$work" && "./$name" a b < "$input" > "$name.got.out" 2> "$name.got.err"); gst=$?
  n=$((n + 1))
  if ! cmp -s "$work/$name.want.out" "$work/$name.got.out" || ! cmp -s "$work/$name.want.err" "$work/$name.got.err" \
     || [ "$wst" -ne "$gst" ]; then
    echo "FAIL $name: status $gst (ocamlrun $wst)"
    diff "$work/$name.want.out" "$work/$name.got.out" | head -10
    diff "$work/$name.want.err" "$work/$name.got.err" | head -10
    fail=1
  fi
done

# The driver: several units in link order, with an interface next to one of them.
if [ $# -eq 0 ]; then
  got=$("$root/nfcxx" "$dir/multi/stack.ml" "$dir/multi/main.ml" -o "$work/multi" && "$work/multi")
  [ "$got" = "top 3, 2 left" ] || { echo "FAIL driver multi: got [$got]"; fail=1; }
  "$root/nfcxx" -c "$dir/multi/main.ml" 2> /dev/null; st=$?
  [ "$st" -eq 2 ] || { echo "FAIL driver: -c with a .ml input gave status $st, not 2"; fail=1; }
  "$root/nfcxx" "$dir/multi/main.ml" "$dir/progs/basics.ml" x.c -o "$work/x" 2> /dev/null; st=$?
  [ "$st" -eq 2 ] || { echo "FAIL driver: a .c input with .ml inputs gave status $st, not 2"; fail=1; }
  printf 'let x = 1 +\n' > "$work/syntax.ml"
  "$root/nfcxx" "$work/syntax.ml" -o "$work/syntax" 2> /dev/null; st=$?
  [ "$st" -eq 1 ] || { echo "FAIL driver: a syntax error gave status $st, not 1"; fail=1; }
  "$root/nfcxx" -g "$dir/progs/uncaught.ml" -o "$work/uncaught_g" 2> /dev/null
  OCAMLRUNPARAM=b "$work/uncaught_g" 2>&1 | grep -q '^Raised at Uncaught in file "uncaught.ml", line 3' \
    || { echo "FAIL driver: -g gives no backtrace locations"; fail=1; }
  "$root/nfcxx" --emit-ir "$dir/progs/exitcode.ml" | grep -q "^(producer \"$producer\")\$" \
    || { echo "FAIL driver: --emit-ir"; fail=1; }
fi

if [ "$fail" -ne 0 ]; then echo "ocamlbc: FAILED"; exit 1; fi
if [ $# -eq 0 ]; then
  echo "ocamlbc: $n programs match ocamlrun (stdout, stderr, exit status); the driver route checks pass"
else
  echo "ocamlbc: $n programs match ocamlrun (stdout, stderr, exit status)"
fi
