#!/usr/bin/env bash
# Link-time optimization on Path B (-flto, docs/notes/pathb-lto.md).
#   - scripts/pathb-lto-merge.rb on IR fixtures (tests/lto/merge): the merged text, the units it leaves out and why, and the
#     refusal when two units define one strong symbol. Needs only ruby.
#   - nfcc and nfcxx with -flto on x86-64 Linux with the Path B harness and QBE (skipped elsewhere): a C program whose units
#     share internal names, next to an object without IR; a C++ program with templates, a local static of an inline function
#     and an exception across units; each checked to run as without -flto, and the C one to have its cross-unit call inlined.
#     Also: the objects link without -flto, -fno-lto, units with other code options, an archive, -g, and a merged module that
#     does not compile (the link then takes the objects as they are).
cd "$(dirname "$0")/../.."
root=$PWD
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; [ -n "${2:-}" ] && echo "$2" | head -10; fail=1; }
d=tests/lto
merge=scripts/pathb-lto-merge.rb

# --- the merge, on fixtures ---------------------------------------------------------------------------------------------
out=$(ruby $merge -o "$tmp/ab.ir" $d/merge/a.ir $d/merge/b.ir $d/merge/abi.ir $d/merge/layout.ir $d/merge/asm.ir $d/merge/unknown.ir); rc=$?
if [ $rc = 0 ] && cmp -s "$tmp/ab.ir" $d/merge/ab.want; then ok "merge: two units (internal names renamed, weak copies kept once, declarations resolved)"
else bad "merge: two units" "status $rc; $(diff "$tmp/ab.ir" $d/merge/ab.want 2>&1 | head -5)"; fi
want="merged $d/merge/a.ir
merged $d/merge/b.ir
left $d/merge/abi.ir: its (abi-type \"Pair\") differs from another unit's
left $d/merge/layout.ir: its layout differs from a.ir's
left $d/merge/asm.ir: an inline asm block next to an internal name that another unit uses
left $d/merge/unknown.ir: a top-level form (future-form) that the merge does not know"
[ "$out" = "$want" ] && ok "merge: the units left out, each with its reason" || bad "merge: the units left out" "$out"
out=$(ruby $merge -o "$tmp/clash.ir" $d/merge/a.ir $d/merge/b.ir $d/merge/clash.ir); rc=$?
if [ $rc = 3 ] && [ ! -e "$tmp/clash.ir" ] && grep -q '"twice" is defined by more than one unit' <<<"$out"; then
  ok "merge: two strong definitions of a symbol are refused (the link reports them)"
else bad "merge: two strong definitions" "status $rc; $out"; fi
out=$(ruby $merge -o "$tmp/one.ir" $d/merge/a.ir); rc=$?
[ $rc = 3 ] && ok "merge: one unit is nothing to merge" || bad "merge: one unit" "status $rc; $out"

# --- the drivers --------------------------------------------------------------------------------------------------------
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ] || [ ! -x build/qbe/qbe ] || [ ! -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ] ||
   ! command -v objcopy >/dev/null; then
  echo "skip the driver tests: x86-64 Linux with the Path B harness, QBE and objcopy"
  exit $fail
fi
export NFCXX_BACKEND=pathb
unset NFCXX_LTO
nfcc=$root/nfcc; nfcxx=$root/nfcxx
has_ir() { readelf -SW "$1" 2>/dev/null | grep -q '\.nfcxx\.lto'; }
calls() { objdump -d --no-show-raw-insn "$1" | awk -v f="<$2>:" '$2 == f { on = 1; next } on && /^$/ { on = 0 } on' | grep -c "call.*<$3>"; }
cd "$tmp"
s=$root/$d/src

# C: the units share internal names; c3.o has no IR
if out=$("$nfcc" -O2 -flto -c "$s/c1.c" -o c1.o 2>&1 && "$nfcc" -O2 -flto -c "$s/c2.c" -o c2.o 2>&1 && "$nfcc" -O2 -c "$s/c3.c" -o c3.o 2>&1); then
  has_ir c1.o && has_ir c2.o && ! has_ir c3.o && ok "C: -flto -c stores the IR in the object, a compile without it does not" || bad "C: the IR section"
  if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c1.o c2.o c3.o -o c-lto 2>&1) && run=$(./c-lto) && [ "$run" = "c1 8 101 7" ]; then
    ok "C: -flto link runs ($run)"
    grep -q 'c1.o: merged' <<<"$out" && grep -q 'c2.o: merged' <<<"$out" && ! grep -q 'c3.o' <<<"$out" &&
      ok "C: the two objects with IR are merged, the third is linked as it is" || bad "C: what was merged" "$out"
    [ "$(calls c-lto main twice)" = 0 ] && ok "C: the call of twice() in the other unit is inlined into main" || bad "C: twice() is still called from main"
    has_ir c-lto && bad "C: the program carries the IR section" || ok "C: the program does not carry the IR"
  else bad "C: -flto link" "$out ${run:-}"; fi
  if out=$("$nfcc" c1.o c2.o c3.o -o c-plain 2>&1) && [ "$(./c-plain)" = "c1 8 101 7" ] && [ "$(calls c-plain main twice)" != 0 ]; then
    ok "C: the same objects link without -flto (complete objects), twice() called"
  else bad "C: the objects without -flto" "$out"; fi
  if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -O2 -flto "$s/c1.c" "$s/c2.c" c3.o -o c-one 2>&1) && [ "$(./c-one)" = "c1 8 101 7" ] && [ "$(calls c-one main twice)" = 0 ]; then
    ok "C: sources and an object in one -flto command"
  else bad "C: one command" "$out"; fi
  # -fno-lto after -flto; a unit with other code options stays its own object; an archive member is not looked into
  "$nfcc" -O2 -flto -fno-lto -c "$s/c2.c" -o c2n.o 2>/dev/null && ! has_ir c2n.o && ok "C: -fno-lto, given last, wins" || bad "C: -fno-lto"
  if "$nfcc" -O2 -flto -fPIC -c "$s/c2.c" -o c2p.o 2>/dev/null && out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c1.o c2p.o c3.o -o c-pic 2>&1) &&
     [ "$(./c-pic)" = "c1 8 101 7" ] && grep -q 'c2p.o: no other object with the same code options' <<<"$out"; then
    ok "C: an object compiled with other code options (-fPIC) is not merged"
  else bad "C: other code options" "$out"; fi
  if ar rcs libc2.a c2.o && out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c1.o c3.o libc2.a -o c-ar 2>&1) && [ "$(./c-ar)" = "c1 8 101 7" ]; then
    ok "C: an archive of -flto objects links (its members are not merged)"
  else bad "C: an archive" "$out"; fi
  if out=$(NFCXX_PATHB_CC=false "$nfcc" -flto c1.o c2.o c3.o -o c-fb 2>&1) && [ "$(./c-fb)" = "c1 8 101 7" ] && grep -q 'did not compile' <<<"$out"; then
    ok "C: a merged module that does not compile: a message, and the link of the objects as they are"
  else bad "C: the fallback" "$out"; fi
  if out=$("$nfcc" -O2 -g -flto -c "$s/c1.c" -o g1.o 2>&1 && "$nfcc" -O2 -g -flto -c "$s/c2.c" -o g2.o 2>&1 &&
           NFCXX_LTO_VERBOSE=1 "$nfcc" -g -flto g1.o g2.o c3.o -o c-g 2>&1) && [ "$(./c-g)" = "c1 8 101 7" ] && grep -q 'g2.o: merged' <<<"$out" &&
     objdump --dwarf=decodedline c-g | grep -q '^c2\.c'; then
    ok "C: -g -flto keeps the line table of each unit"
  else bad "C: -g -flto" "$out"; fi
else bad "C: compile" "$out"; fi

# C++
if out=$("$nfcxx" -std=c++17 -flto -c "$s/x1.cpp" -o x1.o 2>&1 && "$nfcxx" -std=c++17 -flto -c "$s/x2.cpp" -o x2.o 2>&1); then
  if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto x1.o x2.o -o x-lto 2>&1) && run=$(./x-lto) && [ "$run" = "all checks passed" ] &&
     grep -q 'x2.o: merged' <<<"$out"; then
    ok "C++: -flto link of two objects runs"
    [ "$(calls x-lto main _Z6sum_toi)" = 0 ] && ok "C++: sum_to() of the other unit is inlined into main" || bad "C++: sum_to() is still called from main"
  else bad "C++: -flto link" "$out ${run:-}"; fi
  if out=$("$nfcxx" x1.o x2.o -o x-plain 2>&1) && [ "$(./x-plain)" = "all checks passed" ]; then ok "C++: the same objects link without -flto"
  else bad "C++: the objects without -flto" "$out"; fi
  if out=$("$nfcxx" -std=c++17 -flto=auto "$s/x1.cpp" "$s/x2.cpp" -o x-one 2>&1) && [ "$(./x-one)" = "all checks passed" ] &&
     [ "$(calls x-one main _Z6sum_toi)" = 0 ]; then ok "C++: sources in one -flto=auto command"
  else bad "C++: one command" "$out"; fi
  # a g++ object in the link: it has no IR and shares the inline function's local static with the merged module
  if g++ -std=c++17 -c "$s/x2.cpp" -o x2g.o 2>/dev/null && "$nfcxx" -std=c++17 -flto -c "$s/c3.c" -o c3x.o 2>/dev/null; then
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto x1.o c3x.o x2g.o -o x-mix 2>&1) && [ "$(./x-mix)" = "all checks passed" ]; then
      ok "C++: -flto objects next to a g++ object"
    else bad "C++: next to a g++ object" "$out"; fi
  fi
else bad "C++: compile" "$out"; fi
exit $fail
