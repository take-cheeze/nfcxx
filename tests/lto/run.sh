#!/usr/bin/env bash
# Link-time optimization on Path B (-flto, docs/notes/pathb-lto.md).
#   - scripts/pathb-lto-merge.rb on IR fixtures (tests/lto/merge): the merged text, the units it leaves out and why, and the
#     refusal when two units define one strong symbol. Needs only ruby.
#   - nfcc and nfcxx with -flto on x86-64 and arm64 Linux with the Path B harness and QBE (skipped elsewhere): a C program whose units
#     share internal names, next to an object without IR; a C++ program with templates, a local static of an inline function
#     and an exception across units; each checked to run as without -flto, and the C one to have its cross-unit call inlined.
#     Also: the objects link without -flto, -fno-lto, units with other code options, an archive (its members that the link
#     takes are merged, the others are not), definitions made internal in a program and not with -rdynamic or when another
#     file names them, what a dynamic list or a version script exports, the cache, a link that fails by itself, -g, AddressSanitizer and GNU vector helpers, and a merged module that does not compile (the link then
#     takes the objects as they are). Slim objects (-fno-fat-lto-objects), an object joined by ld -r, a thin archive.
#     The merged module's code generated in parts (forced on these small modules).
#   - the gcc backend: nfcxx and nfcc -flto give gcc's own link-time optimization.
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
printf 'main\ncounter\n' > "$tmp/named"
out=$(ruby $merge --internalize="$tmp/named" -o "$tmp/abi.ir" $d/merge/a.ir $d/merge/b.ir); rc=$?
# twice and tmpl are named by nothing else: internal. main is in the list, overridable's kept copy is b's strong one.
if [ $rc = 0 ] && [ "$(tail -1 <<<"$out")" = "internal 4" ] && [ "$(grep -A3 '^(function "twice"' "$tmp/abi.ir" | grep -c '^  (static)')" = 1 ] &&
   [ "$(grep -A3 '^(function "tmpl"' "$tmp/abi.ir" | grep -c '^  (static)')" = 1 ] && ! grep -A3 '^(function "main"' "$tmp/abi.ir" | grep -q '(static)' &&
   grep -q '^(global "shared_weak" int 4 4 (static) (init' "$tmp/abi.ir" && grep -q '^(global "counter" int 4 4 (init' "$tmp/abi.ir"; then
  ok "merge: --internalize makes the definitions no other file names internal"
else bad "merge: --internalize" "status $rc; $out"; fi
out=$(ruby $merge -o "$tmp/one.ir" $d/merge/a.ir); rc=$?
[ $rc = 3 ] && ok "merge: one unit is nothing to merge" || bad "merge: one unit" "status $rc; $out"

# --units: an inline function that both units have belongs to both, any other to its own
ruby $merge --units="$tmp/ab.units" -o "$tmp/ab2.ir" $d/merge/a.ir $d/merge/b.ir > /dev/null
if [ "$(grep -c '^0,1' "$tmp/ab.units")" -ge 1 ] && grep -q "^0,1$(printf '\t')tmpl$" "$tmp/ab.units" && grep -q "^0$(printf '\t')main$" "$tmp/ab.units"; then
  ok "merge: --units"
else bad "merge: --units" "$(cat "$tmp/ab.units")"; fi

# file-scope asm: .globl NAME lines (libstdc++'s <iostream> has one) are kept, once, and their names stay external; a unit
# with any other asm is left out
hex() { printf "$1" | od -An -v -tx1 | tr -d ' \n'; }
for u in a b; do cp $d/merge/$u.ir "$tmp/asm-$u.ir"; printf '(asm-decl %s00)\n' "$(hex '.globl twice\n.globl elsewhere')" >> "$tmp/asm-$u.ir"; done
cp $d/merge/b.ir "$tmp/asm-c.ir"; printf '(asm-decl %s00)\n' "$(hex '.globl twice\ntwice: ret')" >> "$tmp/asm-c.ir"
out=$(ruby $merge --internalize="$tmp/named" -o "$tmp/asm.ir" "$tmp/asm-a.ir" "$tmp/asm-b.ir"); rc=$?
out2=$(ruby $merge -o "$tmp/asm2.ir" "$tmp/asm-a.ir" "$tmp/asm-c.ir")
if [ $rc = 0 ] && [ "$(grep -c '^(asm-decl' "$tmp/asm.ir")" = 1 ] && ! grep -A3 '^(function "twice"' "$tmp/asm.ir" | grep -q '(static)' &&
   grep -q 'asm-c.ir: a file-scope asm block$' <<<"$out2"; then ok "merge: file-scope asm that only makes symbols external"
else bad "merge: file-scope asm" "status $rc; $out $out2"; fi

# a constant that every call passes: stored in the parameter's slot. Not in a function whose address is taken, that has a
# call with another value, that is external, or that is given a constant of another type
fn() { printf '(function "%s"\n  (ret int)\n  (params (param %%0 "a" int) (param %%1 "b" %s))\n%s  (slot "a" int 4 4)\n  (slot "b" %s 4 4)\n  (store int $"a" %%0)\n  (store %s $"b" %%1)\n  (return (load int $"a"))\n)\n\n' "$1" "$3" "$2" "$3" "$3"; }
st=$'  (static)\n'
{ fn all "$st" int; fn taken "$st" int; fn differs "$st" int; fn external "" int; fn type "$st" long
  printf '(function "main"\n  (ret int)\n  (params)\n'
  for f in all taken external type; do printf '  (eval (call int &"%s" (const int 5) (const int 7)))\n  (eval (call int &"%s" (const int 6) (const int 7)))\n' $f $f; done
  printf '  (eval (call int &"differs" (const int 5) (const int 7)))\n  (eval (call int &"differs" (const int 5) (const int 8)))\n  (eval &"taken")\n  (return (const int 0))\n)\n'
} > "$tmp/cp.ir"
got=$(ruby -r"$root/scripts/pathb-lto-constparam.rb" -e 'f = File.read(ARGV[0]).split(/^(?=\()/); n = PathbLtoConstParam.run(f); puts n; f.each { |t| t.scan(/^  \(store int \S+ \(const.*/) { |l| puts "#{t[/"\w+"/]}#{l}" } }' "$tmp/cp.ir")
want='2
"all"  (store int $"b" (const int 7))
"differs"  (store int $"a" (const int 5))'
if [ "$got" = "$want" ]; then ok "constant parameters: the ones that every call agrees on"
else bad "constant parameters" "$got"; fi

# inline asm: only the names that are words of a template keep theirs; none is safe when a template can put one together
got=$(ruby -r"$root/scripts/pathb-lto-merge.rb" -e '
  w = ->(s) { PathbLtoMerge.asm_words(["(function \"f\"\n  (asm-block \"#{s.unpack1("H*")}\" (opnd in \"r\" 4 $\"x\")))\n"]) }
  puts w.("bswap   %0").key?("\"helper\""), w.("call helper").key?("\"helper\""), w.("bl _helper").key?("\"helper\""), w.("movq %%rax, 8(%1)").nil?
  puts w.("call help%c0").nil?, w.("call %c0er").nil?, w.("jmp %l[out]").nil?, w.(".macro m a\n call \\a\n .endm").nil?' | tr '\n' ' ')
if [ "$got" = "false true true false true true false true " ]; then ok "inline asm: the names that a template spells"
else bad "inline asm: the names that a template spells" "$got"; fi
# ... so an asm block without a name in it neither keeps a unit out nor stops --internalize
sed "s/\"call helper\"/\"$(printf 'nop' | od -An -tx1 | tr -d ' \n')\"/" $d/merge/asm.ir > "$tmp/nop.ir"
out=$(ruby $merge --internalize="$tmp/named" -o "$tmp/nop-out.ir" $d/merge/a.ir "$tmp/nop.ir"); rc=$?
if [ $rc = 0 ] && grep -q 'merged .*nop.ir' <<<"$out" && grep -q '^internal [1-9]' <<<"$out"; then ok "merge: an inline asm block that spells no name"
else bad "merge: an inline asm block that spells no name" "status $rc; $out"; fi

# long double thunks: the entry thunk of a function goes with its definition (__nfcxx_ldr_F), which stays external
printf '%s\n' '(ir-module "a")' '' '(x87-thunk call "third" 0 16)' '(function "main" (ret int) (params)' '  (call void &"__nfcxx_x87c_third"))' > "$tmp/ld1.ir"
printf '%s\n' '(ir-module "b")' '' '(x87-thunk entry "third" global 0 16)' '(function "__nfcxx_ldr_third" (ret void) (params)' '  (return))' > "$tmp/ld2.ir"
printf 'main\n' > "$tmp/ld.named"
if out=$(ruby $merge --internalize="$tmp/ld.named" -o "$tmp/ld.ir" "$tmp/ld1.ir" "$tmp/ld2.ir") && grep -q '^(x87-thunk entry "third"' "$tmp/ld.ir" && ! grep -q '(static)' "$tmp/ld.ir"; then
  ok "merge: the entry thunk of a long double function"
else bad "merge: the entry thunk of a long double function" "$out $(cat "$tmp/ld.ir")"; fi

# --- the drivers --------------------------------------------------------------------------------------------------------
if [ "$(uname -s)" = Darwin ]; then tests/lto/macos.sh || fail=1; exit $fail; fi   # (Mach-O: a script of its own)
if [ "$(uname -s)" != Linux ] || ! [[ "$(uname -m)" =~ ^(x86_64|aarch64)$ ]] || [ ! -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ] ||
   ! command -v objcopy >/dev/null; then
  echo "skip the driver tests: x86-64 or arm64 Linux with the Path B harness and objcopy"
  exit $fail
fi
export NFCXX_BACKEND=pathb
unset NFCXX_LTO
nfcc=$root/nfcc; nfcxx=$root/nfcxx
has_ir() { readelf -SW "$1" 2>/dev/null | grep -q '\.nfcxx\.lto'; }
calls() { objdump -d --no-show-raw-insn "$1" | awk -v f="<$2>:" '$2 == f { on = 1; next } on && /^$/ { on = 0 } on' | grep -cE "[[:space:]](call|bl)[[:space:]].*<$3>"; }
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
    # twice() and pick() are named by c1.o and c2.o only: internal, and twice() is gone once inlined. outside() is c3.o's.
    if grep -q 'definitions made internal' <<<"$out" && ! nm c-lto | grep -qE ' [Tt] (twice|pick)$' && nm c-lto | grep -q ' T outside$'; then
      ok "C: definitions that no other file of the link names are internal (twice() is dropped after inlining)"
    else bad "C: internal definitions" "$out $(nm c-lto | grep -E ' (twice|pick|outside)$')"; fi
    if out2=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto -rdynamic c1.o c2.o c3.o -o c-dyn 2>&1) && [ "$(./c-dyn)" = "c1 8 101 7" ] &&
       grep -q ' 0 definitions made internal' <<<"$out2" && nm -D c-dyn | grep -q ' T twice$'; then
      ok "C: -rdynamic exports the program's symbols, so nothing is made internal"
    else bad "C: -rdynamic" "$out2"; fi
    # c4.o (no IR) calls twice(): it stays external
    printf 'int twice(int); int four(void) { return twice(2); }\n' > c4.c
    if "$nfcc" -O2 -c c4.c -o c4.o 2>/dev/null && out2=$("$nfcc" -flto c1.o c2.o c3.o c4.o -o c-ext 2>&1) && [ "$(./c-ext)" = "c1 8 101 7" ] &&
       nm c-ext | grep -q ' T twice$'; then ok "C: a definition that an object without IR calls stays external"
    else bad "C: a definition another object names" "$out2"; fi
  else bad "C: -flto link" "$out ${run:-}"; fi
  if out=$("$nfcc" c1.o c2.o c3.o -o c-plain 2>&1) && [ "$(./c-plain)" = "c1 8 101 7" ] && [ "$(calls c-plain main twice)" != 0 ]; then
    ok "C: the same objects link without -flto (complete objects), twice() called"
  else bad "C: the objects without -flto" "$out"; fi
  if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -O2 -flto "$s/c1.c" "$s/c2.c" c3.o -o c-one 2>&1) && [ "$(./c-one)" = "c1 8 101 7" ] && [ "$(calls c-one main twice)" = 0 ]; then
    ok "C: sources and an object in one -flto command"
  else bad "C: one command" "$out"; fi
  # ... whose temporaries are slim; when their code cannot be generated at the link, the sources are compiled again
  if out=$(NFCXX_PATHB_CC=false NFCXX_LTO_VERBOSE=1 "$nfcc" -O2 -flto "$s/c1.c" "$s/c2.c" c3.o -o c-onef 2>&1) && [ "$(./c-onef)" = "c1 8 101 7" ] &&
     grep -q 'the object has no code' <<<"$out"; then ok "C: one command: slim temporaries, compiled again as ordinary objects when the link cannot generate their code"
  else bad "C: one command, the fallback" "$out"; fi
  # -fno-lto after -flto; a unit with other code options stays its own object; an archive member is not looked into
  "$nfcc" -O2 -flto -fno-lto -c "$s/c2.c" -o c2n.o 2>/dev/null && ! has_ir c2n.o && ok "C: -fno-lto, given last, wins" || bad "C: -fno-lto"
  if "$nfcc" -O2 -flto -fPIC -c "$s/c2.c" -o c2p.o 2>/dev/null && out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c1.o c2p.o c3.o -o c-pic 2>&1) &&
     [ "$(./c-pic)" = "c1 8 101 7" ] && grep -q 'c2p.o: left as it is (no other object with the same code options' <<<"$out"; then
    ok "C: an object compiled with other code options (-fPIC) is not merged"
  else bad "C: other code options" "$out"; fi
  # an archive: the member the link takes (c2.o) is merged, the one it does not take (unused.o, which defines main too) is not
  printf 'int main(void) { return 9; }\nint unused_fn(void) { return 1; }\n' > unused.c
  if "$nfcc" -O2 -flto -c unused.c -o unused.o 2>/dev/null && rm -f libc2.a && ar rcs libc2.a unused.o c2.o &&
     out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c1.o c3.o libc2.a -o c-ar 2>&1) && [ "$(./c-ar)" = "c1 8 101 7" ] &&
     grep -q 'libc2.a(c2.o): merged' <<<"$out" && ! grep -q 'unused.o' <<<"$out" && [ "$(calls c-ar main twice)" = 0 ] &&
     ! nm c-ar | grep -q unused_fn; then
    ok "C: the archive member the link takes is merged, the other member is not taken"
  else bad "C: an archive" "$out"; fi
  if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c1.o c3.o -L. -lc2 -o c-l 2>&1) && [ "$(./c-l)" = "c1 8 101 7" ] &&
     grep -q 'libc2.a(c2.o): merged' <<<"$out" && [ "$(calls c-l main twice)" = 0 ]; then
    ok "C: the same archive through -l"
  else bad "C: an archive through -l" "$out"; fi
  # the module's code generated in parts (forced: these modules are far below the size that is cut): internal names cross
  # the cuts and are local again in the program, whose external symbols are the same
  if out=$(NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_VERBOSE=1 NFCXX_LTO_INTERNALIZE=0 "$nfcc" -flto c1.o c2.o c3.o -o c-part 2>&1) &&
     grep -q "the module's code was generated in [23] parts" <<<"$out" && [ "$(./c-part)" = "c1 8 101 7" ] &&
     NFCXX_LTO_PARTITIONS=0 NFCXX_LTO_INTERNALIZE=0 "$nfcc" -flto c1.o c2.o c3.o -o c-whole 2>/dev/null &&
     [ "$(nm -g --defined-only c-part | awk '{print $3}' | sort)" = "$(nm -g --defined-only c-whole | awk '{print $3}' | sort)" ] &&
     nm c-part | grep -q ' [tdb] .*\.lto[01]$'; then ok "C: the module's code generated in parts: the same program and the same external symbols"
  else bad "C: code generation in parts" "$out"; fi
  # an ordinary compile in parts (NFCXX_PARTS_MIN_IR): the IR passes write the parts, and the code is that of a module cut by
  # pathb-lto-split.rb (--ir-opt=none: no passes); when a part does not compile, the object is that of the unit in one piece
  cat > big.c <<'C'
#include <stdio.h>
static int n = 3;
static const char *name(int i) { return i > 1 ? "many" : "one"; }
__attribute__((noinline)) static int f(int a) { return a * n; }
__attribute__((noinline)) int g(int a) { n++; return f(a) + 1; }
int main(void) { int a = g(4); int b = f(2); printf("%d %d %s\n", a, b, name(a)); return 0; }
C
  if out=$(NFCXX_PARTS_MIN_IR=1 NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_JOBS=2 NFCXX_LTO_VERBOSE=1 "$nfcc" -O2 -c big.c -o big-part.o 2>&1) &&
     ! grep -q "one piece" <<<"$out" && "$nfcc" big-part.o -o big-part 2>/dev/null && [ "$(./big-part)" = "17 8 many" ] &&
     NFCXX_LTO_PARTITIONS=0 "$nfcc" -O2 -c big.c -o big-whole.o 2>/dev/null && ! cmp -s big-part.o big-whole.o &&
     [ "$(nm big-part.o | awk '$2 != "r" { print $2, $3 }' | sort)" = "$(nm big-whole.o | awk '$2 != "r" { print $2, $3 }' | sort)" ]; then
    ok "C: a unit compiled in parts: the same program and symbols"
  else bad "C: a unit compiled in parts" "$out"; fi
  if out=$(NFCXX_PATHB_CC=/bin/false NFCXX_PARTS_MIN_IR=1 NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_JOBS=2 NFCXX_LTO_VERBOSE=1 \
           "$nfcc" -O2 -c big.c -o big-fail.o 2>&1) && grep -q "one piece (part" <<<"$out" && cmp big-fail.o big-whole.o; then
    ok "C: a unit whose parts do not compile is compiled whole"
  else bad "C: a unit whose parts do not compile" "$out"; fi
  # a part's exception tables use the other parts' functions that let no exception out (the nothrow exchange; a part with
  # no table does not wait for the answer): user's only call is of quiet, which another part defines, so its table has no
  # call site, as in the unit compiled whole
  cat > eh-part.cpp <<'C'
#include <cstdio>
struct Guard { int *p; ~Guard() { ++*p; } };
int may_throw(int x);
int quiet(int x);
int deeper(int x);
__attribute__((noinline)) int user(int x, int *n) { Guard g{n}; return quiet(x) + 1; }
__attribute__((noinline)) int thrower(int x, int *n) { Guard g{n}; return may_throw(x) + 1; }
__attribute__((noinline)) int may_throw(int x) { if (x > 100) throw x; return x + 1; }
__attribute__((noinline)) int deeper(int x) { return x ^ 5; }
__attribute__((noinline)) int quiet(int x) { return deeper(x) * 3 + 1; }
int main() { int n = 0; int r = user(2, &n) + thrower(3, &n); try { thrower(200, &n); } catch (int e) { r += e; } std::printf("%d %d\n", r, n); return 0; }
C
  table() { readelf -SW "$1" | awk '/gcc_except_table/ && !/rela/ { sub(/.*PROGBITS */, ""); n += strtonum("0x" $3) } END { print n + 0 }'; }
  if out=$(NFCXX_PARTS_MIN_IR=1 NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=6 NFCXX_LTO_JOBS=2 NFCXX_LTO_VERBOSE=1 "$nfcxx" -O2 -c eh-part.cpp -o eh-part.o 2>&1) &&
     ! grep -q "one piece" <<<"$out" && "$nfcxx" eh-part.o -o eh-part 2>/dev/null && [ "$(./eh-part)" = "228 3" ] &&
     NFCXX_LTO_PARTITIONS=0 "$nfcxx" -O2 -c eh-part.cpp -o eh-whole.o 2>/dev/null && ! cmp -s eh-part.o eh-whole.o &&
     [ "$(table eh-part.o)" != 0 ] && [ "$(table eh-part.o)" = "$(table eh-whole.o)" ]; then
    ok "C++: a unit compiled in parts: the exception tables of the unit compiled whole"
  else bad "C++: a unit compiled in parts: exception tables ($(table eh-part.o) bytes, whole $(table eh-whole.o))" "$out"; fi
  # an object that ld -r joined from two units, and a thin archive (its member is a file of its own)
  if ld -r c1.o c2.o -o c12.o && out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c12.o c3.o -o c-r 2>&1) && [ "$(./c-r)" = "c1 8 101 7" ] &&
     grep -q 'c12.o\[2\]: merged' <<<"$out" && [ "$(calls c-r main twice)" = 0 ]; then ok "C: an object joined by ld -r has its two units merged"
  else bad "C: an ld -r object" "$out"; fi
  if rm -f thin.a && ar rcsT thin.a c2.o && out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto c1.o c3.o thin.a -o c-thin 2>&1) && [ "$(./c-thin)" = "c1 8 101 7" ] &&
     grep -q 'thin.a(c2.o): merged' <<<"$out" && [ "$(calls c-thin main twice)" = 0 ]; then ok "C: a thin archive's member is merged"
  else bad "C: a thin archive" "$out"; fi
  # -flto=thin: the units are not merged; each is compiled with copies of the other units' small functions it calls
  if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto=thin c1.o c2.o c3.o -o c-tn 2>&1) && [ "$(./c-tn)" = "c1 8 101 7" ] &&
     grep -q 'thin: unit 0: 1 functions imported' <<<"$out" && grep -q 'c2.o: compiled with its imports' <<<"$out" &&
     [ "$(calls c-tn main twice)" = 0 ] && nm c-tn | grep -q ' T twice$'; then
    ok "C: -flto=thin inlines across units without merging them"
  else bad "C: -flto=thin" "$out"; fi
  # ... the internal names of c2.c that the copy of twice() needs are c2.c's under a name of their own, local in the program,
  # and c1.c's own static helper() of the same name is another function
  if [ "$(nm c-tn | grep -c ' t helper\.lto[0-9]*$')" = 1 ] && [ "$(nm c-tn | grep -c ' t helper$')" = 1 ] && ! nm c-tn | grep -q ' [TD] .*\.lto[0-9]'; then
    ok "C: -flto=thin: what an imported copy names of its unit stays that unit's, and local"
  else bad "C: -flto=thin, internal names" "$(nm c-tn | grep -E 'helper|lto[0-9]')"; fi
  # ... NFCXX_LTO_CACHE: a second link takes every unit's object from the cache, and gives the same program
  rm -rf tcache
  if NFCXX_LTO_CACHE="$tmp/tcache" "$nfcc" -flto=thin c1.o c2.o c3.o -o c-tn1 2>/dev/null &&
     out=$(NFCXX_LTO_CACHE="$tmp/tcache" NFCXX_LTO_VERBOSE=1 "$nfcc" -flto=thin c1.o c2.o c3.o -o c-tn2 2>&1) &&
     grep -q '2 units compiled side by side, 2 from the cache' <<<"$out" && cmp -s c-tn c-tn2 && [ "$(./c-tn2)" = "c1 8 101 7" ]; then
    ok "C: -flto=thin with a cache compiles nothing the second time"
  else bad "C: -flto=thin, the cache" "$out"; fi
  # ... and after a change to one unit, the unit that imports nothing from it comes from the cache
  { cat "$s/c1.c"; echo 'int added_later(int x) { return x + 1; }'; } > c1x.c
  if "$nfcc" -O2 -flto -c c1x.c -o c1x.o 2>/dev/null &&
     out=$(NFCXX_LTO_CACHE="$tmp/tcache" NFCXX_LTO_VERBOSE=1 "$nfcc" -flto=thin c1x.o c2.o c3.o -o c-tn3 2>&1) &&
     grep -q '2 units compiled side by side, 1 from the cache' <<<"$out" && [ "$(./c-tn3)" = "c1 8 101 7" ]; then
    ok "C: -flto=thin with a cache compiles only the unit that changed"
  else bad "C: -flto=thin, the cache after a change" "$out"; fi
  # ... and for the merged module: whole when nothing changed, and by its parts after a change (c1y.c: a constant in main)
  sed 's/return ok ? 0 : 1;/return ok ? 0 : 2;/' "$s/c1.c" > c1y.c; "$nfcc" -O2 -flto -c c1y.c -o c1y.o 2>/dev/null
  mlink() { NFCXX_LTO_CACHE="$tmp/mcache" NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_VERBOSE=1 "$nfcc" -flto "$@" 2>&1; }
  if out=$(mlink c1.o c2.o c3.o -o c-mc1) && grep -q '0 of [23] parts are from the cache' <<<"$out" &&
     out=$(mlink c1.o c2.o c3.o -o c-mc2) && grep -q "the module's code is from the cache" <<<"$out" && cmp -s c-mc1 c-mc2 &&
     out=$(mlink c1y.o c2.o c3.o -o c-mc3) && grep -q '[12] of [23] parts are from the cache' <<<"$out" && [ "$(./c-mc3)" = "c1 8 101 7" ] &&
     NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 "$nfcc" -flto c1y.o c2.o c3.o -o c-mc4 2>/dev/null && cmp -s c-mc3 c-mc4; then
    ok "C: -flto with a cache: the module, then the parts that did not change, and the program is the same as without"
  else bad "C: -flto, the cache" "$out"; fi
  # what the output exports stays external: a dynamic list (by path: it was once taken for a harmless option), -rdynamic,
  # a shared library's interface; and a version script lets the rest be internal
  printf '%s\n' '#include <dlfcn.h>' 'int main(void) { int (*f)(int) = (int (*)(int))dlsym(RTLD_DEFAULT, "plugin_api"); return f ? f(4) : 99; }' > pm.c
  echo 'int secret(int x) { return x * 3; }' > pc.c
  echo 'int secret(int); int plugin_api(int x) { return secret(x) + 1; }' > pa.c
  echo '{ plugin_api; };' > p.list; echo '{ global: plugin_api; local: *; };' > p.map
  echo 'int plugin_api(int); int main(void) { return plugin_api(4); }' > pu.c
  if "$nfcc" -O2 -flto -c pm.c -o pm.o 2>/dev/null && "$nfcc" -O2 -fPIC -flto -c pa.c -o pa.o 2>/dev/null && "$nfcc" -O2 -fPIC -flto -c pc.c -o pc.o 2>/dev/null &&
     "$nfcc" -O2 -flto -c pa.c -o pa1.o 2>/dev/null && "$nfcc" -O2 -flto -c pc.c -o pc1.o 2>/dev/null; then
    for m in -flto -flto=thin; do
      for o in "-Wl,--dynamic-list=$tmp/p.list" "-Wl,--dynamic-list,p.list" -rdynamic; do
        out=$("$nfcc" $m pm.o pa1.o pc1.o -ldl "$o" -o c-dl 2>&1); ./c-dl; got=$?
        [ "$got" = 13 ] && ok "C: $m ${o/$tmp/DIR}: an exported function stays" || bad "C: $m $o: dlsym, exit $got" "$out"
      done
      out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" $m -shared pa.o pc.o -Wl,--version-script=p.map -o libp.so 2>&1) && "$nfcc" pu.c -L. -lp -Wl,-rpath,"$tmp" -o c-pu 2>/dev/null; ./c-pu; got=$?
      if [ "$got" = 13 ] && nm -D libp.so | grep -q ' T plugin_api$' && ! grep -q 'no definition is made internal' <<<"$out"; then ok "C: $m -shared with a version script"
      else bad "C: $m -shared with a version script, exit $got" "$out"; fi
    done
    out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto -shared pa.o pc.o -Wl,--version-script=p.map -o libp.so 2>&1)
    grep -q '^nfcxx: -flto: 1 definitions made internal' <<<"$out" && ok "C: ... what the script makes local is internal" || bad "C: a version script's local names" "$out"
    out=$("$nfcc" -flto -shared pa.o pc.o -o libp.so 2>&1); nm -D libp.so | grep -q ' T secret$' && ok "C: -shared keeps the library's interface" || bad "C: -shared, the interface" "$out"
  else bad "C: the units of the export checks" ""; fi
  # a link that fails by itself is not compiled for: a missing file, an undefined name
  for l in "c1.o c2.o c3.o nothere.o" "c1.o c3.o"; do
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto $l -o c-no 2>&1); then bad "C: a link that must fail ($l)" "$out"
    elif grep -q 'the link fails without -flto too' <<<"$out" && grep -q 'nothere.o\|undefined reference to .twice\|undefined symbol twice' <<<"$out"; then ok "C: a link that fails by itself is reported at once ($l)"
    else bad "C: a failing link ($l)" "$out"; fi
  done
  # slim objects (-fno-fat-lto-objects): the IR and the unit's symbols, no code; the link compiles them, merged or alone
  if out=$("$nfcc" -O2 -flto -fno-fat-lto-objects -c "$s/c1.c" -o s1.o 2>&1 && "$nfcc" -O2 -flto -fno-fat-lto-objects -c "$s/c2.c" -o s2.o 2>&1) &&
     has_ir s1.o && nm s1.o | grep -q ' T main$' && nm s1.o | grep -q ' U twice$' && [ "$(size s1.o | awk 'NR == 2 { print $1 }')" -lt 64 ]; then
    ok "C: -fno-fat-lto-objects writes the IR and the unit's symbols, and no code"
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto s1.o s2.o c3.o -o c-slim 2>&1) && [ "$(./c-slim)" = "c1 8 101 7" ] && grep -q 's2.o: merged' <<<"$out" &&
       [ "$(calls c-slim main twice)" = 0 ] && cmp -s c-slim c-lto; then ok "C: slim objects link to the program the fat ones give"
    else bad "C: slim objects" "$out"; fi
    # slim objects, thin, with -g: the lines of c2.c's twice(), inlined into main, are in the program's table
    if "$nfcc" -O2 -g -flto -fno-fat-lto-objects -c "$s/c1.c" -o sg1.o 2>/dev/null && "$nfcc" -O2 -g -flto -fno-fat-lto-objects -c "$s/c2.c" -o sg2.o 2>/dev/null &&
       out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -g -flto=thin sg1.o sg2.o c3.o -o c-sgt 2>&1) && [ "$(./c-sgt)" = "c1 8 101 7" ] &&
       grep -q 'sg2.o: compiled with its imports' <<<"$out" && [ "$(calls c-sgt main twice)" = 0 ] &&
       objdump --dwarf=decodedline c-sgt | awk '$1 == "c2.c" && $2 ~ /^[0-9]+$/' | grep -q .; then
      ok "C: slim objects with -g, linked thin: the inlined code keeps its unit's lines"
    else bad "C: slim objects, -g -flto=thin" "$out"; fi
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -g -flto sg1.o sg2.o c3.o -o c-sgf 2>&1) && [ "$(./c-sgf)" = "c1 8 101 7" ] && grep -q 'sg2.o: merged' <<<"$out" &&
       objdump --dwarf=decodedline c-sgf | awk '$1 == "c2.c" && $2 ~ /^[0-9]+$/' | grep -q .; then
      ok "C: slim objects with -g, merged: the inlined code keeps its unit's lines"
    else bad "C: slim objects, -g -flto" "$out"; fi
    if "$nfcc" -O2 -flto -fno-fat-lto-objects -fPIC -c "$s/c2.c" -o s2p.o 2>/dev/null && out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto s1.o s2p.o c3.o -o c-slim1 2>&1) &&
       [ "$(./c-slim1)" = "c1 8 101 7" ] && grep -q 's2p.o: compiled alone' <<<"$out"; then ok "C: a slim object that cannot be merged is compiled alone at the link"
    else bad "C: a slim object alone" "$out"; fi
    if rm -f libs2.a && ar rcs libs2.a s2.o && out=$(NFCXX_LTO_VERBOSE=1 "$nfcc" -flto s1.o c3.o libs2.a -o c-slima 2>&1) && [ "$(./c-slima)" = "c1 8 101 7" ] &&
       grep -q 'libs2.a(s2.o): merged' <<<"$out"; then ok "C: a slim object in an archive"
    else bad "C: a slim object in an archive" "$out"; fi
    if out=$("$nfcc" s1.o s2.o c3.o -o c-slimn 2>&1); then bad "C: slim objects linked without -flto" "the link succeeded"
    elif grep -q '__nfcxx_slim_object_link_with_flto' <<<"$out"; then ok "C: slim objects do not link without -flto"
    else bad "C: slim objects linked without -flto" "$out"; fi
    if out=$(NFCXX_PATHB_CC=false "$nfcc" -flto s1.o s2.o c3.o -o c-slimf 2>&1); then bad "C: slim objects whose IR does not compile" "the link succeeded"
    elif grep -q 'the object has no code' <<<"$out"; then ok "C: slim objects whose IR does not compile: the link fails and says why"
    else bad "C: slim objects whose IR does not compile" "$out"; fi
  else bad "C: -fno-fat-lto-objects" "$out $(nm s1.o 2>&1 | head -5)"; fi
  if out=$(NFCXX_PATHB_CC=false "$nfcc" -flto c1.o c2.o c3.o -o c-fb 2>&1) && [ "$(./c-fb)" = "c1 8 101 7" ] && grep -q 'did not compile' <<<"$out"; then
    ok "C: a merged module that does not compile: a message, and the link of the objects as they are"
  else bad "C: the fallback" "$out"; fi
  if out=$("$nfcc" -O2 -g -flto -c "$s/c1.c" -o g1.o 2>&1 && "$nfcc" -O2 -g -flto -c "$s/c2.c" -o g2.o 2>&1 &&
           NFCXX_LTO_VERBOSE=1 "$nfcc" -g -flto g1.o g2.o c3.o -o c-g 2>&1) && [ "$(./c-g)" = "c1 8 101 7" ] && grep -q 'g2.o: merged' <<<"$out" &&
     ! nm c-g | grep -q ' [Tt] twice$' && objdump --dwarf=decodedline c-g | grep -q '^c2\.c'; then
    # twice() of c2.c is inlined into main and gone as a function: its lines are in the table through the copy
    ok "C: -g -flto: code inlined from another unit keeps its file and lines"
  else bad "C: -g -flto" "$out"; fi
  printf 'static inline int in_header(int x) {\n  int y = x * 3;\n  return y + 1;\n}\n' > dg.h
  printf '#include "dg.h"\nint main(int c, char **v) {\n  return in_header(c) - 4;\n}\n' > dg.c
  if "$nfcc" -O2 -g dg.c -o dg 2>/dev/null && ./dg && objdump --dwarf=decodedline dg | grep -q '^dg\.h  *[23] '; then
    ok "C: -g: code inlined from a header keeps the header's lines"
  else bad "C: -g, a header's lines" "$(objdump --dwarf=decodedline dg 2>&1 | grep '^dg' | head -5)"; fi
else bad "C: compile" "$out"; fi

# the 32-bit x86 target (scripts/pathb-cc.rb --i386): ELF32 objects carry the IR too. No driver links them (the programs are
# free-standing, linked by ld), so the link step is run on the ld command itself.
printf 'void pb_putu(unsigned long v);\nint twice(int);\nstatic int helper(int x) { return x + 1; }\nint pb_main(void) { pb_putu(twice(helper(20))); return twice(4) == 8 ? 0 : 1; }\n' > i1.c
printf 'static int helper(int x) { return x * 7; }\nint twice(int x) { return helper(x) - 5 * x; }\n' > i2.c
if gcc -m32 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -O1 -fno-builtin -c "$root/tests/pathb-i386/rt.c" -o irt.o 2>/dev/null; then
  if out=$("$root/scripts/pathb-cc.rb" --i386 --lto i1.c -o i1.o 2>&1 && "$root/scripts/pathb-cc.rb" --i386 --lto i2.c -o i2.o 2>&1) && has_ir i1.o &&
     out=$(NFCXX_LTO_VERBOSE=1 ruby "$root/scripts/pathb-lto.rb" --dir="$tmp/ilto" -- ld -m elf_i386 -o i.exe irt.o i1.o i2.o 2>&1 >i.cmd) &&
     grep -q 'i2.o: merged' <<<"$out" && grep -q 'definitions made internal' <<<"$out" && xargs -d '\n' -a i.cmd env && [ "$(calls i.exe pb_main twice)" = 0 ]; then
    ok "i386: ELF32 objects are merged for an ld command, twice() inlined"
    if ./i.exe >i.out 2>/dev/null; [ "$(cat i.out)" = 42 ]; then ok "i386: the program runs"; else echo "skip the i386 run: this host does not run 32-bit programs"; fi
  else bad "i386: -flto" "$out"; fi
else echo "skip i386: no gcc -m32"; fi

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
  # -flto=thin: exceptions, inline functions and templates of both units, each unit compiled with its imports
  if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto=thin x1.o x2.o -o x-thin 2>&1) && [ "$(./x-thin)" = "all checks passed" ] &&
     grep -q 'x2.o: compiled with its imports' <<<"$out" && [ "$(calls x-thin main _Z6sum_toi)" = 0 ]; then
    ok "C++: -flto=thin link of two objects runs, sum_to() inlined into main"
  else bad "C++: -flto=thin" "$out"; fi
  # the code generated in parts: an exception crosses a cut, and the nothrow analysis is the whole module's (the exception
  # tables are no larger than the whole module's by more than the padding of three parts)
  if out=$(NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto x1.o x2.o -o x-part 2>&1) &&
     grep -q "the module's code was generated in 3 parts" <<<"$out" && [ "$(./x-part)" = "all checks passed" ]; then
    ok "C++: the module's code generated in parts"
    tw=$(size -A x-lto | awk '$1 == ".gcc_except_table" { print $2 }'); tp=$(size -A x-part | awk '$1 == ".gcc_except_table" { print $2 }')
    [ -n "$tw" ] && [ "$tp" -le $((tw + 64)) ] && ok "C++: the parts' exception tables are the whole module's ($tp against $tw bytes)" ||
      bad "C++: the parts' exception tables" "$tp against $tw bytes"
  else bad "C++: code generation in parts" "$out"; fi
  # AddressSanitizer units merge with each other, and the checks still fire in the merged module
  printf 'int get(int *p, int i);\nint main(int c, char **v) { int a[4] = {1, 2, 3, 4}; return get(a, c + 1) - 3; }\n' > as1.cpp
  printf 'int get(int *p, int i) { return p[i]; }\n' > as2.cpp
  "$nfcxx" -flto -c as2.cpp -o as2p.o 2>/dev/null
  if out=$("$nfcxx" -fsanitize=address -flto -c as1.cpp -o as1.o 2>&1 && "$nfcxx" -fsanitize=address -flto -c as2.cpp -o as2.o 2>&1) && has_ir as1.o; then
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" -fsanitize=address -flto as1.o as2.o -o as-lto 2>&1) && grep -q 'as2.o: merged' <<<"$out" && ./as-lto &&
       ./as-lto 1 2 3 4 5 2>&1 | grep -q 'ERROR: AddressSanitizer'; then ok "C++: -fsanitize=address units are merged and the checks report"
    else bad "C++: -fsanitize=address with -flto" "$out"; fi
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" -fsanitize=address -flto as1.o as2p.o -o as-mix 2>&1) && ./as-mix && grep -q 'no other object with the same code options' <<<"$out"; then
      ok "C++: an AddressSanitizer unit is not merged with a plain one"
    else bad "C++: AddressSanitizer next to a plain unit" "$out"; fi
  else echo "skip -fsanitize=address with -flto: ${out:-no IR}" | head -2; fi
  # virtual calls: one known target is called directly behind a test of the loaded pointer (scripts/pathb-lto-devirt.rb).
  # vp.cpp is a class the link does not see: dlopen loads it, and its object goes the other way of that test
  cp "$s/dv.h" "$s"/dv?.cpp . && cp "$s/dvp.cpp" .
  if out=$("$nfcxx" -O2 -flto -c dv1.cpp -o dv1.o 2>&1 && "$nfcxx" -O2 -flto -c dv2.cpp -o dv2.o 2>&1 && "$nfcxx" -O2 -fPIC -shared dvp.cpp -o libdvp.so 2>&1 &&
           "$nfcxx" dv1.o dv2.o -ldl -o dv-plain 2>&1); then
    want=$(./dv-plain "$tmp/libdvp.so")
    for m in -flto -flto=thin; do
      out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" $m dv1.o dv2.o -ldl -o dv-lto 2>&1); got=$(./dv-lto "$tmp/libdvp.so"; echo "exit $?")
      [ -n "$want" ] && [ "$got" = "$want"$'\nexit 0' ] && grep -q 'plugin 1007' <<<"$got" && ok "C++: $m with virtual calls, and a class that only dlopen brings" ||
        bad "C++: $m, virtual calls: $got, want $want" "$out"
    done
    for m in -flto -flto=thin; do
      out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" $m dv1.o dv2.o -ldl -o dv-lto 2>&1); n=$(sed -n 's/^nfcxx: -flto: \([0-9]*\) virtual calls.*/\1/p' <<<"$out")
      [ "${n:-0}" -ge 5 ] && ! NFCXX_LTO_DEVIRT=0 NFCXX_LTO_VERBOSE=1 "$nfcxx" $m dv1.o dv2.o -ldl -o dv-no 2>&1 | grep -q 'virtual calls' && ok "C++: $m: $n virtual calls have one known target" ||
        bad "C++: $m: the virtual calls with one target" "$out"
    done
    # an alias of a variable has no type of its own: the declaration next to it stays in the merged module
    printf 'extern "C" { int gv = 5; extern int gv_alias __attribute__((alias("gv"))); }\nint get_alias();\nint main() { int a = get_alias(); return a == 6 && gv == 6 && gv_alias == 6 ? 0 : 1; }\n' > al1.cpp
    printf 'extern "C" int gv_alias;\nint get_alias() { return ++gv_alias; }\n' > al2.cpp
    "$nfcxx" -O2 -flto -c al1.cpp -o al1.o; "$nfcxx" -O2 -flto -c al2.cpp -o al2.o
    for m in -flto -flto=thin; do
      if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" $m al2.o al1.o -o al 2>&1) && ./al && [ "$(grep -cE ': (merged|compiled with its imports)$' <<<"$out")" = 2 ]; then ok "$m: an alias of a variable"
      else bad "$m: an alias of a variable" "$out"; fi
    done
    # thin: an inline target that the calling unit cannot import (it needs too much) is not named there: only the vtable of
    # its own unit keeps it, and the link would miss it
    printf '#include "dv.h"\n#include <cstdio>\nint main() { Fn *f = make_fn(2); std::printf("%%ld\\n", f->at(5)); delete f; }\n' > dn1.cpp
    { echo '#include "dv.h"'; echo 'inline __attribute__((noinline)) long far_away(long x) { return x + 7; }'
      echo 'struct Lin : Fn { long k; Lin(long k) : k(k) {} long at(long x) const override { return far_away(x) * k; } };'
      echo 'Fn *make_fn(long k) { return new Lin(k); }'; } > dn2.cpp
    if out=$("$nfcxx" -O2 -flto -c dn1.cpp -o dn1.o 2>&1 && "$nfcxx" -O2 -flto -c dn2.cpp -o dn2.o 2>&1 && NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto=thin dn1.o dn2.o -o dn 2>&1) &&
       [ "$(./dn)" = 24 ] && ! grep -q 'dn1.o: merged' <<<"$out" && ! grep -q 'virtual calls' <<<"$out"; then ok "C++: -flto=thin leaves a virtual call whose target cannot be imported"
    else bad "C++: -flto=thin, a target that cannot be imported" "$out"; fi
  else bad "C++: the units with virtual calls" "$out"; fi
  # GNU vector helpers (a native object per unit) go into the link next to the merged module
  if out=$("$nfcxx" -O2 -flto -c "$s/v1.cpp" -o v1.o 2>&1 && "$nfcxx" -O2 -flto -c "$s/v2.cpp" -o v2.o 2>&1) && readelf -SW v1.o | grep -q '\.nfcxx\.lto\.vh'; then
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto v1.o v2.o -o v-lto 2>&1) && grep -q 'v2.o: merged' <<<"$out" && [ "$(./v-lto)" = 121 ]; then
      ok "C++: units with GNU vector helpers are merged, the helpers linked"
    else bad "C++: GNU vector helpers" "$out"; fi
  else echo "skip the vector helpers with -flto: ${out:-no helpers in this build}" | head -2; fi
  # ... with GNU vectors alone (v1.cpp has x86's intrinsics); thread-locals (one that another unit defines, one of an inline function,
  # one of a unit with a constructor); an inline long double function. In every mode, from fat and from slim objects
  cat > m1.cpp <<'C'
#include <cstdio>
#include "m.h"
int main() {
  int a[4] = {1, 2, 3, 4}, b[4] = {10, 20, 30, 40};
  counter += 2; bump(); next_id();
  long double r = half(3.0L) + third(9.0L);
  std::printf("%d %d %d %d %.3Lf\n", vsum(a, b), counter, next_id(), made.v, r);
}
C
  cat > m.h <<'C'
typedef int v4 __attribute__((vector_size(16)));
struct Made { int v; Made(); };
extern __thread int counter;
extern thread_local Made made;
int vsum(const int *a, const int *b);
void bump();
long double third(long double x);
inline int next_id() { static thread_local int id = 40; return ++id; }
inline long double half(long double x) { return x / 2; }
C
  cat > m2.cpp <<'C'
#include "m.h"
__thread int counter = 5;
thread_local Made made;
Made::Made() : v(counter) {}
void bump() { counter *= 3; next_id(); }
int vsum(const int *a, const int *b) { v4 c = *(const v4 *)a + *(const v4 *)b; int t[4]; *(v4 *)t = c; return t[0] + t[1] + t[2] + t[3]; }
long double third(long double x) { return half(x) / 1.5L; }
C
  # (arm64: long double calls are opt-in, docs/notes/pathb-longdouble.md; the switch is the front end's, so the link does without)
  for f in m1 m2; do
    out=$(export NFCXX_LONG_DOUBLE_ABI=aarch64; "$nfcxx" -std=c++17 -O2 -fPIC -flto -c $f.cpp -o $f.o 2>&1 && "$nfcxx" -std=c++17 -O2 -fPIC -flto -fno-fat-lto-objects -c $f.cpp -o s$f.o 2>&1) || bad "C++: compile $f.cpp" "$out"
  done
  "$nfcxx" m1.o m2.o -o m-plain 2>/dev/null; want=$(./m-plain)
  [ "$want" = "110 21 43 21 4.500" ] && ok "C++: thread-locals, vectors and long double without -flto" || bad "C++: m-plain" "$want"
  for o in "m1.o m2.o" "sm1.o sm2.o"; do
    for m in "-flto" "-flto=thin" "-flto -static" "parts"; do
      rm -f m-lto
      if [ "$m" = parts ]; then out=$(NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto $o -o m-lto 2>&1)
      else out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" $m $o -o m-lto 2>&1); fi
      [ "$(./m-lto)" = "110 21 43 21 4.500" ] && [ "$(grep -cE 'm[12]\.o: (merged|compiled with its imports)$' <<<"$out")" = 2 ] &&
        ok "C++: $m of $o: thread-locals, vectors and long double" || bad "C++: $m of $o: thread-locals, vectors and long double" "$out"
    done
    for m in -flto -flto=thin; do
      rm -f libm2.so m-so; second=${o#* }; first=${o% *}
      if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" $m -shared $second -o libm2.so 2>&1) && out+=$("$nfcxx" $m $first -L. -lm2 -Wl,-rpath,"$tmp" -o m-so 2>&1) &&
         [ "$(./m-so)" = "110 21 43 21 4.500" ]; then ok "C++: $m -shared of $second"
      else bad "C++: $m -shared of $second" "$out"; fi
    done
  done
  # long double: a variadic function that only a call thunk names (static, across a cut; in an archive), and a caller without IR
  # (arm64, NO_HERE: Path B refuses a long double argument to a variadic function of the same unit there, and its va_arg of a
  # long double reads a wrong value, with or without -flto)
  printf '#include <cstdarg>\n#include <cstdio>\nlong double third(long double);\nint vsumld(int n, ...);\nint outside();\n#ifdef NO_HERE\nstatic int here(int, double) { return 9; }\n#else\n__attribute__((noinline)) static int here(int n, ...) { va_list a; va_start(a, n); long double x = va_arg(a, long double); va_end(a); return (int)(x * n); }\n#endif\nint main() { std::printf("%%d %%d %%d\\n", here(2, 4.5L), vsumld(2, 1.5L, 2.5L), outside()); }\n' > n1.cpp
  printf '#include <cstdarg>\n#ifdef NO_HERE\nint vsumld(int n, ...) { return n * 2; }\n#else\nint vsumld(int n, ...) { va_list a; va_start(a, n); long double s = 0; while (n--) s += va_arg(a, long double); va_end(a); return (int)s; }\n#endif\n' > n2.cpp
  printf 'long double third(long double x) { return x / 3; }\n' > n3.cpp
  printf 'long double third(long double);\nint outside() { return (int)third(21.0L); }\n' > n4.cpp
  here=; [ "$(uname -m)" = aarch64 ] && here=-DNO_HERE
  if out=$(export NFCXX_LONG_DOUBLE_ABI=aarch64
           for f in n1 n2 n3; do "$nfcxx" $here -O2 -flto -c $f.cpp -o $f.o && "$nfcxx" $here -O2 -flto -fno-fat-lto-objects -c $f.cpp -o s$f.o || exit 1; done
           "$nfcxx" -O2 -c n4.cpp -o n4.o) 2>&1; then
    rm -f libn2.a libsn2.a; ar rcs libn2.a n2.o; ar rcs libsn2.a sn2.o
    for l in "n1.o n3.o n4.o libn2.a" "sn1.o sn3.o n4.o libsn2.a"; do
      for m in -flto -flto=thin parts; do
        rm -f n-lto
        if [ $m = parts ]; then out=$(NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=4 NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto $l -o n-lto 2>&1)
        else out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" $m $l -o n-lto 2>&1); fi
        [ "$(./n-lto)" = "9 4 7" ] && ! grep -q 'did not' <<<"$out" && ok "C++: $m of $l: long double thunks" || bad "C++: $m of $l: long double thunks" "$out"
      done
    done
  else bad "C++: the units with long double thunks" "$out"; fi
  # C++ from slim objects: exceptions, templates, inline functions
  if out=$("$nfcxx" -std=c++17 -flto -fno-fat-lto-objects -c "$s/x1.cpp" -o sx1.o 2>&1 && "$nfcxx" -std=c++17 -flto -fno-fat-lto-objects -c "$s/x2.cpp" -o sx2.o 2>&1); then
    for m in -flto -flto=thin; do
      rm -f x-slim; out=$("$nfcxx" $m sx1.o sx2.o -o x-slim 2>&1) && [ "$(./x-slim)" = "all checks passed" ] && ok "C++: $m of slim objects" || bad "C++: $m of slim objects" "$out"
    done
  else bad "C++: slim objects" "$out"; fi
  # a g++ object in the link: it has no IR and shares the inline function's local static with the merged module
  if g++ -std=c++17 -c "$s/x2.cpp" -o x2g.o 2>/dev/null && "$nfcxx" -std=c++17 -flto -c "$s/c3.c" -o c3x.o 2>/dev/null; then
    if out=$(NFCXX_LTO_VERBOSE=1 "$nfcxx" -flto x1.o c3x.o x2g.o -o x-mix 2>&1) && [ "$(./x-mix)" = "all checks passed" ]; then
      ok "C++: -flto objects next to a g++ object"
    else bad "C++: next to a g++ object" "$out"; fi
  fi
else bad "C++: compile" "$out"; fi

# the gcc backend: the objects carry gcc's intermediate code and the link runs gcc's link-time step
if [ -x "$root/build/edg/bin/eccp" ] && ! cc --version 2>/dev/null | grep -qi clang; then
  export NFCXX_BACKEND=gcc
  if out=$("$nfcxx" -std=c++17 -O2 -flto -c "$s/x1.cpp" -o gx1.o 2>&1 && "$nfcxx" -std=c++17 -O2 -flto -c "$s/x2.cpp" -o gx2.o 2>&1) &&
     readelf -SW gx1.o | grep -q '\.gnu\.lto_'; then
    if out=$("$nfcxx" -flto gx1.o gx2.o -o gx-lto 2>&1) && [ "$(./gx-lto)" = "all checks passed" ] && ! nm gx-lto | grep -q ' T _Z6sum_toi$'; then
      ok "gcc backend: -flto objects carry gcc's intermediate code, and the link runs gcc's step (sum_to() is no longer external)"
    else bad "gcc backend: -flto link" "$out"; fi
    if out=$("$nfcxx" -flto -fno-lto gx1.o gx2.o -o gx-plain 2>&1) && [ "$(./gx-plain)" = "all checks passed" ] && nm gx-plain | grep -q ' T _Z6sum_toi$'; then
      ok "gcc backend: -fno-lto links the same objects by their own code"
    else bad "gcc backend: -fno-lto link" "$out"; fi
  else bad "gcc backend: -flto compile" "$out"; fi
  # nfcc: the C is gcc's own, and so is the option
  if out=$("$nfcc" -O2 -flto -c "$s/c1.c" -o gc1.o 2>&1 && "$nfcc" -O2 -flto -c "$s/c2.c" -o gc2.o 2>&1 && "$nfcc" -O2 -c "$s/c3.c" -o gc3.o 2>&1) &&
     readelf -SW gc1.o | grep -q '\.gnu\.lto_' && out=$("$nfcc" -flto gc1.o gc2.o gc3.o -o gc-lto 2>&1) && [ "$(./gc-lto)" = "c1 8 101 7" ] &&
     ! nm gc-lto | grep -q ' T twice$'; then ok "gcc backend: nfcc -flto is gcc's link-time optimization"
  else bad "gcc backend: nfcc -flto" "$out"; fi
else
  echo "skip the gcc backend: no eccp, or cc is clang"
fi
exit $fail
