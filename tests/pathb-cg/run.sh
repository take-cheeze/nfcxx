#!/bin/bash
# tools/pathb-cg, Path B's own code generator for x86-64 Linux (docs/notes/pathb-cg.md): QBE's tests and those in cases/
# through it; random functions (fuzz.rb), whose results have to be QBE's; random
# signatures (abi.rb), whose callers and callees are QBE's and the C compiler's too; random loops (loops.rb), vectorized; a module of which QBE gets a part; and the
# driver's switch, NFCXX_PATHB_CODEGEN=own, with and without -g.
#   tests/pathb-cg/run.sh   (PATHB_CG_FUZZ: random programs of 8 functions, default 200; PATHB_CG_SEED; JOBS)
cd "$(dirname "$0")/../.." || exit 1
repo=$PWD
[ "$(uname -sm)" = "Linux x86_64" ] || { echo "pathb-cg: skipped (needs x86-64 Linux)"; exit 0; }
[ -x build/qbe/qbe ] || { echo "pathb-cg: skipped (needs scripts/setup-qbe.sh)"; exit 0; }
cg=$(ruby scripts/pathb-cg.rb) || exit 1
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
jobs=${JOBS:-$(nproc)}
fail=0
result() { # NAME LOG: ok when the log has no line that starts with FAIL
  if grep -q '^FAIL' "$2"; then grep -A12 '^FAIL' "$2" | head -40; echo "FAIL $1"; fail=1
  else echo "ok $1: $(grep -c '^ok' "$2") pass"; fi
}
export repo work cg
# (a function that fails, and is not one that the tool refuses, is an error)
printf '#!/bin/sh\nNFCXX_PATHB_CG=strict exec "%s" "--qbe=%s/build/qbe/qbe" "$@"\n' "$cg" "$repo" > "$work/pathb-cg"
chmod +x "$work/pathb-cg"

# QBE's test script writes to one place in /tmp: each test gets its own
sed -e 's|^dir=.*|dir=$repo/3rd/qbe/tools|' -e 's|^tmp=.*|tmp=$TMPDIR/qbe|' 3rd/qbe/tools/test.sh > "$work/test.sh"
ssa() {
  TMPDIR=$(mktemp -d "$work/t.XXXXXX"); export TMPDIR
  if out=$(cd "$repo/3rd/qbe" && bin=$work/pathb-cg timeout 60 sh "$work/test.sh" "$1" 2>&1); then echo "ok $1"
  else printf 'FAIL %s\n%s\n' "$1" "$out"; fi
  rm -rf "$TMPDIR"
}
export -f ssa
ls "$repo"/3rd/qbe/test/[!_]*.ssa "$repo"/tests/pathb-cg/cases/*.ssa |
  xargs -P "$jobs" -I{} bash -c 'ssa "$1" > "$(mktemp "$work/ssa.XXXXXX")"' _ {}
cat "$work"/ssa.* > "$work/ssa"; result "QBE's tests and cases/" "$work/ssa"
avx=; grep -qw avx2 /proc/cpuinfo && avx=-Y || echo "skipped: loops of 32-byte vectors (needs AVX2)"
export avx
for y in "" $avx; do
  v=$work/v$y; mkdir "$v"; cp "$work/test.sh" "$v/"; printf '#!/bin/sh\nexec "%s" -V -F %s "$@"\n' "$work/pathb-cg" "$y" > "$v/pathb-cg"; chmod +x "$v/pathb-cg"
  ls "$repo"/3rd/qbe/test/vec-*.ssa "$repo"/3rd/qbe/test/{loop,sum,prime,mem1,mem2,mem3}.ssa "$repo"/tests/pathb-cg/cases/vec-*.ssa |
    v=$v xargs -P "$jobs" -I{} bash -c 'work=$v ssa "$1" > "$(mktemp "$v/ssa.XXXXXX")"' _ {}
  cat "$v"/ssa.* > "$v/ssa"; result "QBE's loops, vectorized${y:+ ($y)}" "$v/ssa"
done

fuzz() {
  local p=$work/f$1 opt   # (every other one with an option that changes frames, addresses or registers)
  case $(($1 % 8)) in 1) opt="-G strong" ;; 3) opt="-G all" ;; 5) opt=-n ;; 7) opt=-A ;; 2) opt=-V ;; 6) opt="-V $avx" ;; *) opt= ;; esac
  ruby tests/pathb-cg/fuzz.rb "$1" 8 "$p" && build/qbe/qbe -o "$p.q.s" "$p.il" && "$work/pathb-cg" $opt -o "$p.x.s" "$p.il" &&
    cc -w -no-pie -o "$p.q" "$p.c" "$p.q.s" -lstdc++ && cc -w -no-pie -o "$p.x" "$p.c" "$p.x.s" -lstdc++ || { echo "FAIL seed $1"; return; }
  timeout 20 "$p.q" > "$p.qo"; echo "status $?" >> "$p.qo"
  timeout 20 "$p.x" > "$p.xo"; echo "status $?" >> "$p.xo"
  if cmp -s "$p.qo" "$p.xo"; then echo "ok seed $1"; else echo "FAIL seed $1"; diff "$p.qo" "$p.xo" | head -6; fi
  rm -f "$p".*
}
export -f fuzz
from=${PATHB_CG_SEED:-1}
seq "$from" $((from + ${PATHB_CG_FUZZ:-200} - 1)) |
  xargs -P "$jobs" -I{} bash -c 'fuzz "$1" > "$work/fuzz.$1" 2>&1' _ {}
cat "$work"/fuzz.* > "$work/fuzz"; result "random functions" "$work/fuzz"

# the calling convention: the same signatures compiled by this, by QBE and by the C compiler, which call each other
abi() {
  local p=$work/a$1 x
  ruby tests/pathb-cg/abi.rb "$1" 10 "$p" && "$work/pathb-cg" -o "$p.x1.s" "$p.il" && "$work/pathb-cg" -o "$p.x2.s" "$p.2.il" &&
    build/qbe/qbe -o "$p.q2.s" "$p.2.il" || { echo "FAIL seed $1"; return; }
  for x in x q; do
    cc -O1 -w -no-pie -o "$p.$x" "$p.c" "$p.x1.s" "$p.${x}2.s" && timeout 20 "$p.$x" > "$p.o" || { echo "FAIL seed $1 ($x)"; head -5 "$p.o"; return; }
  done
  echo "ok seed $1"
  rm -f "$p".*
}
export -f abi
seq "$from" $((from + ${PATHB_CG_FUZZ:-200} / 5 - 1)) | xargs -P "$jobs" -I{} bash -c 'abi "$1" > "$work/abi.$1" 2>&1' _ {}
cat "$work"/abi.* > "$work/abi"; result "random signatures" "$work/abi"

# loops of vectors: what they leave in memory has to be what QBE's scalar loops leave. Most are vectorized. With -Y: behind an
# instruction that writes the high half of a register comes vzeroupper before a call, a return or an instruction of SSE.
cat > "$work/dirty.awk" <<'EOF'
/^[^ \t.#\/].*:$/ { dirty = 0 }
/ymm/ { dirty = 1 }
/vzeroupper/ { dirty = 0 }
dirty && (/\t(call|ret)/ || /^\t[^v.][a-z0-9]* .*xmm/) { print FNR ": " $0; bad = 1 }
END { exit bad }
EOF
as=$(ruby scripts/qbe-as.rb) || as=
export as
loops() {
  local p=$work/l$1 n opt exact= least=15   # (without -F: the bits of the scalar loop)
  case $(($1 % 8)) in 0) opt="-V -F" ;; 1) opt="-V $avx" exact=exact ;; 2) opt="-V -F $avx" ;; 3) opt=-V exact=exact ;; 4) opt=-V exact=mixed least=4 ;; 5) opt="-V $avx" exact=mixed least=4 ;; 6) opt=-V exact=straight ;; *) opt="-V $avx" exact=straight ;; esac
  ruby tests/pathb-cg/loops.rb "$1" 40 $exact > "$p.il" && build/qbe/qbe -o "$p.q.s" "$p.il" && "$work/pathb-cg" $opt -o "$p.x.s" "$p.il" &&
    cc -no-pie -o "$p.q" "$p.q.s" 2> "$p.w" && cc -no-pie -o "$p.x" "$p.x.s" || { echo "FAIL seed $1"; return; }
  timeout 20 "$p.q" > "$p.qo"; timeout 20 "$p.x" > "$p.xo"; echo "status $?" >> "$p.xo"; echo "status 0" >> "$p.qo"
  n=$(grep -c 'movups %[xy]mm\|pshufd \$238\|vpmaskmov' "$p.x.s")
  if ! cmp -s "$p.qo" "$p.xo"; then echo "FAIL seed $1"; diff "$p.qo" "$p.xo" | head -6
  elif ! awk -f "$work/dirty.awk" "$p.x.s" > "$p.w"; then echo "FAIL seed $1: no vzeroupper"; head -3 "$p.w"
  elif [ -n "$as" ] && ! "$as" -o "$p.o" "$p.x.s" 2> "$p.w"; then echo "FAIL seed $1: qbe-as"; head -3 "$p.w"
  elif [ "$n" -lt "$least" ]; then echo "FAIL seed $1: only $n vector stores and sums"
  else echo "ok seed $1"; fi
  rm -f "$p".*
}
export -f loops
seq "$from" $((from + ${PATHB_CG_FUZZ:-200} / 5 - 1)) | xargs -P "$jobs" -I{} bash -c 'loops "$1" > "$work/loops.$1" 2>&1' _ {}
cat "$work"/loops.* > "$work/loops"; result "random loops" "$work/loops"
# an index that is extended without its sign in a loop that counts with one may step by 4 GB once: a comparison more, of its last value (that the
# loop is right then: cases/vec-edge.ssa)
loop() { # EXT START CC
  printf 'export function $f(l %%a, w %%s, w %%n) {\n@b\n\tjmp @h\n@h\n\t%%i =w phi @b %s, @l %%j\n\t%%c =w %s %%i, %%n\n\tjnz %%c, @l, @e\n@l\n\t%%x =l %s %%i\n\t%%o =l mul %%x, 4\n\t%%p =l add %%a, %%o\n\tstorew 7, %%p\n\t%%j =w add %%i, 1\n\tjmp @h\n@e\n\tret\n}\n' "$2" "$3" "$1" |
    "$work/pathb-cg" -V > "$work/index.s"; echo "$(grep -c 'movups %xmm' "$work/index.s")$(grep -q '^.cmpq' "$work/index.s" && echo +)"
}
for c in "extsw %s csltw 1" "extuw %s csltw 1+" "extuw 0 csltw 1" "extuw %s cultw 1" "extsw %s cultw 1+" "extsw %s cnew 1+"; do
  set -- $c
  if [ "$(loop "$1" "$2" "$3")" = "$4" ]; then echo "ok $c"; else echo "FAIL $c"; fi
done > "$work/index"; result "loops whose index is extended" "$work/index"

# the options: -G stops a function whose array overflows, -n leaves the SSE registers alone, -A has no rip-relative address, -S no tail call, -N no null check that the processor makes
cat > "$work/opt.il" <<'EOF'
type :big = { l 9 }
export function w $smash(l %n) {
@start
	%a =l alloc8 24
	jmp @loop
@loop
	%i =l phi @start 0, @loop %j
	%p =l add %a, %i
	storeb 65, %p
	%j =l add %i, 1
	%c =w cultl %j, %n
	jnz %c, @loop, @done
@done
	%r =w loadub %a
	ret %r
}
export function w $last(w %a) {
@start
	%r =w call $next(w %a)
	ret %r
}
export function :big $copy(:big %x) {
@start
	%a =l alloc16 72
	blit %x, %a, 72
	call $see(l %a, l $there, l extern $far)
	ret %a
}
data $there = { w 1 }
EOF
printf '#include <stdlib.h>\nint far; int next(int x) { return x + 1; } int last(int); struct big { long x[9]; } copy(struct big); int smash(long);\nvoid see(long *p, int *t, int *f) { p[8] += *t + (f == &far); }\nint main(int c, char **v) { struct big b = {{1,2,3,4,5,6,7,8,9}}; b = copy(b); return b.x[0] != 1 || b.x[8] != 11 || last(4) != 5 || smash(atoi(v[1])) != 65; }\n' > "$work/opt.c"
options() {
  local o out=
  for o in "" "-G strong" "-G all" -n -A -S; do
    "$work/pathb-cg" $o -o "$work/opt.s" "$work/opt.il" && cc -no-pie -w -o "$work/opt" "$work/opt.c" "$work/opt.s" && "$work/opt" 24 || { echo "FAIL $o"; continue; }
    case $o in
      -G*) out=$( ("$work/opt" 28) 2>&1); [ $? = 134 ] && grep -q smashing <<<"$out" ;;
      -n) ! grep -q xmm "$work/opt.s" ;;
      -A) grep -q 'movq \$there, ' "$work/opt.s" && grep -q 'movq \$far, ' "$work/opt.s" && ! grep -q GOTPCREL "$work/opt.s" ;;
      -S) ! grep -q 'jmp next' "$work/opt.s" && grep -q 'callq next' "$work/opt.s" ;;
      "") grep -q 'jmp next' "$work/opt.s" ;;
    esac && echo "ok $o" || echo "FAIL $o: ${out-}"
  done
  # -N: the null check goes before a load that is used and before a store, not before a call, another page or a load that nothing uses
  local f
  for f in "gone %v =w loadsw %q|%q 16|ret %v" "gone storew 1, %q|%q 4092|ret 0" "gone %u =w vloadub %q|%q 0|ret 0" "stays storew 1, %q|%q 4096|ret 0" \
    "stays %v =w loadsw %q|%q 16|ret 0" "stays call \$g()|%q 0|ret 0"; do
    printf 'export function w $f(l %%p) {\n@s\n\t%%c =w ceql %%p, 0\n\tjnz %%c, @t, @g\n@t\n\tcall $pathb_check(w 1, w 5)\n\thlt\n@g\n\t%s =l add %%p, %s\n\t%s\n\t%s\n}\n' \
      %q "$(cut -d'|' -f2 <<<"$f" | cut -d' ' -f2)" "$(cut -d'|' -f1 <<<"${f#* }")" "$(cut -d'|' -f3 <<<"$f")" > "$work/null.il"
    "$work/pathb-cg" -N -o "$work/null.s" "$work/null.il" && "$work/pathb-cg" -o "$work/kept.s" "$work/null.il" && grep -q pathb_check "$work/kept.s" &&
      case $f in gone*) ! grep -q pathb_check "$work/null.s" ;; *) grep -q pathb_check "$work/null.s" ;; esac && echo "ok -N $f" || echo "FAIL -N $f"
  done
  # (values in slots that change places)
  ruby -e 'n = 24; puts "export function w $main() {\n@s"; n.times { |i| puts "  %a#{i} =l call $id(l #{i})" }
    puts "@l"; n.times { |i| puts "  %x#{i} =l phi @s %a#{i}, @l %x#{i ^ 1}" }
    puts "  %i =l phi @s 0, @l %j\n  %j =l add %i, 1\n  %c =w cultl %j, 6\n  jnz %c, @l, @e\n@e\n  %s0 =l copy 0"
    n.times { |i| puts "  %t#{i} =l mul %s#{i}, 3\n  %s#{i + 1} =l add %t#{i}, %x#{i}" }
    want = (0...n).reduce(0) { |s, i| (s * 3 + (i ^ 1)) % 2**64 }
    puts "  %w =w cnel %s#{n}, #{want}\n  ret %w\n}\nexport function l $id(l %x) {\n@s\n  ret %x\n}"' > "$work/opt2.il"
  "$work/pathb-cg" -n -o "$work/opt.s" "$work/opt2.il" && ! grep -q xmm "$work/opt.s" && grep -q 'popq [-0-9]' "$work/opt.s" &&
    cc -no-pie -o "$work/opt" "$work/opt.s" && "$work/opt" && echo "ok -n: spilled values" || echo "FAIL -n: spilled values"
}
options > "$work/options" 2>&1; result "options" "$work/options"

# QBE is not run when nothing is refused; the data is written as it writes it
data() {
  local f
  printf '#!/bin/sh\nexit 9\n' > "$work/noqbe"; chmod +x "$work/noqbe"
  cat > "$work/data.il" <<'EOF'
data $a = { w 1 -2 s_1.5, d d_-2.25, b "x\"y\n" 0 255, h -1 }
export thread data $t = align 32 { z 100 }
section "my.sec" "aw" data $s = { l $a+8 $"q u", z 3, z 5, b -1, z 2 }
common data $c = align 4 { z 12 }
thread data $u = { l -9223372036854775808 }
EOF
  build/qbe/qbe "$work/data.il" | grep -v GNU-stack > "$work/data.q"
  NFCXX_PATHB_CG=strict "$cg" "--qbe=$work/noqbe" "$work/data.il" | grep -v GNU-stack > "$work/data.x"
  cmp "$work/data.q" "$work/data.x" && echo "ok data" || { echo "FAIL data"; diff "$work/data.q" "$work/data.x"; }
}
data > "$work/data" 2>&1; result "data" "$work/data"

# a function that is refused is QBE's, its neighbours are ours, and they call each other
cat > "$work/part.il" <<'EOF'
export function w $second(w %n, ...) {
@start
	%big =l alloc8 5000000000
	%ap =l alloc8 32
	vastart %ap
	%a =w vaarg %ap
	ret %a
}
export function w $main() {
@start
	%r =w call $second(w 1, ..., w 42)
	%c =w cnew %r, 42
	ret %c
}
EOF
if NFCXX_PATHB_CG=strict,stats "$cg" --qbe=build/qbe/qbe -o "$work/part.s" "$work/part.il" 2> "$work/part.err" &&
   grep -q '1 compiled, 1 refused' "$work/part.err" && cc -o "$work/part" "$work/part.s" && "$work/part"; then echo "ok a part of the module"
else echo "FAIL a part of the module"; cat "$work/part.err"; fail=1; fi

# the driver
if [ -x build/pathb/cmake/bin/cpfe ]; then
  cat > "$work/d.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
int main(void) {
  int a[] = {5, 3, 9, 1, 7};
  double s = 0;
  qsort(a, 5, sizeof *a, cmp);
  for (int i = 0; i < 5; i++) s = s * 10 + a[i];
  printf("%.1f\n", s / 2);
  return 0;
}
EOF
  # who makes the code: this by default, QBE when it is asked for (this one's labels are .Lxbb)
  for c in "default::1" "own:own:1" "qbe:qbe:0"; do
    IFS=: read -r name set own <<< "$c"
    NFCXX_PATHB_CODEGEN=$set NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -O2 -S "$work/d.c" -o "$work/w.s" 2> "$work/w.err" || cat "$work/w.err"
    if [ "$(grep -q '\.Lxbb' "$work/w.s" && echo 1 || echo 0)" = "$own" ]; then echo "ok the choice: $name"; else echo "FAIL the choice: $name"; fail=1; fi
  done
  export NFCXX_PATHB_CODEGEN=own NFCXX_PATHB_CG=strict NFCXX_PATHB_FALLBACK=error QBE=$work/noqbe
  if ./nfcc -O2 -c "$work/d.c" -o "$work/d.o" 2> "$work/d.err" && ./nfcc -O2 -g -c "$work/d.c" -o "$work/dg.o" 2>> "$work/d.err" &&
     cc -o "$work/d" "$work/d.o" && [ "$("$work/d")" = 6789.5 ] && ./nfcc -O2 -S "$work/d.c" -o "$work/d.s" &&
     grep -q '\.Lxbb' "$work/d.s"; then   # (its own labels)
    for o in d dg; do objcopy -O binary -j .text "$work/$o.o" "$work/$o.text"; done
    if cmp "$work/d.text" "$work/dg.text" && readelf -S "$work/dg.o" | grep -q '\.debug_line'; then echo "ok the driver"
    else echo "FAIL the driver with -g"; fail=1; fi
  else echo "FAIL the driver"; tail -5 "$work/d.err"; fail=1; fi
  # --avx2 needs no QBE
  echo 'void f(int *a, int *b, int n) { for (int i = 0; i < n; i++) a[i] += b[i]; }' > "$work/y.c"
  if ruby scripts/pathb-cc.rb --vectorize --avx2 "$work/y.c" -o "$work/y.o" 2> "$work/d.err" && objdump -d "$work/y.o" | grep -q 'vpaddd.*ymm'; then echo "ok the driver: --avx2"
  else echo "FAIL the driver: --avx2"; tail -5 "$work/d.err"; fail=1; fi
fi
exit $fail
