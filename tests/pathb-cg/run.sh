#!/bin/bash
# tools/pathb-cg, Path B's own code generator for x86-64 Linux (docs/notes/pathb-cg.md): the tests of the IL (tests/il) and those in cases/
# through it; random functions (fuzz.rb), whose results have to be those of the C++ that il-c.rb makes of them; random
# signatures (abi.rb), whose callers and callees are the C compiler's too; random loops (loops.rb), vectorized; input that is not
# the IL; and the driver, with and without -g.
#   tests/pathb-cg/run.sh   (PATHB_CG_FUZZ: random programs of 8 functions, default 200; PATHB_CG_SEED; JOBS)
cd "$(dirname "$0")/../.." || exit 1
repo=$PWD
[ "$(uname -sm)" = "Linux x86_64" ] || { echo "pathb-cg: skipped (needs x86-64 Linux)"; exit 0; }
. tests/pathb-cg/ref.sh
cg=$(ruby scripts/pathb-cg.rb) || exit 1
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
jobs=${JOBS:-$(nproc)}
fail=0
result() { # NAME LOG: ok when the log has no line that starts with FAIL
  if grep -q '^FAIL' "$2"; then grep -A12 '^FAIL' "$2" | head -40; echo "FAIL $1"; fail=1
  else echo "ok $1: $(grep -c '^ok' "$2") pass"; fi
}
export repo work cg
printf '#!/bin/sh\nexec "%s" "$@"\n' "$cg" > "$work/pathb-cg"
chmod +x "$work/pathb-cg"

# the script of the IL's tests writes to one place in /tmp: each test gets its own
sed -e 's|^dir=.*|dir=$repo/tests/il/tools|' -e 's|^tmp=.*|tmp=$TMPDIR/qbe|' tests/il/tools/test.sh > "$work/test.sh"
ssa() {
  TMPDIR=$(mktemp -d "$work/t.XXXXXX"); export TMPDIR
  if out=$(cd "$repo/tests/il" && bin=$work/pathb-cg timeout 60 sh "$work/test.sh" "$1" 2>&1); then echo "ok $1"
  else printf 'FAIL %s\n%s\n' "$1" "$out"; fi
  rm -rf "$TMPDIR"
}
export -f ssa
ls "$repo"/tests/il/[!_]*.ssa "$repo"/tests/pathb-cg/cases/*.ssa |
  xargs -P "$jobs" -I{} bash -c 'ssa "$1" > "$(mktemp "$work/ssa.XXXXXX")"' _ {}
cat "$work"/ssa.* > "$work/ssa"; result "tests/il and cases/" "$work/ssa"
avx=; grep -qw avx2 /proc/cpuinfo && avx=-Y || echo "skipped: loops of 32-byte vectors (needs AVX2)"
export avx
for y in "" $avx; do
  v=$work/v$y; mkdir "$v"; cp "$work/test.sh" "$v/"; printf '#!/bin/sh\nexec "%s" -V -F %s "$@"\n' "$work/pathb-cg" "$y" > "$v/pathb-cg"; chmod +x "$v/pathb-cg"
  ls "$repo"/tests/il/vec-*.ssa "$repo"/tests/il/{loop,sum,prime,mem1,mem2,mem3}.ssa "$repo"/tests/pathb-cg/cases/vec-*.ssa |
    v=$v xargs -P "$jobs" -I{} bash -c 'work=$v ssa "$1" > "$(mktemp "$v/ssa.XXXXXX")"' _ {}
  cat "$v"/ssa.* > "$v/ssa"; result "tests/il's loops, vectorized${y:+ ($y)}" "$v/ssa"
done

# temporaries in memory, as mrbbc's lowering writes them, take no room in the frame once they are values: 4000 of them in a function that
# is 2000 calls deep would need 64 MB
awk 'BEGIN {
  print "export function w $deep(w %n) {\n@start"
  for (i = 0; i < 4000; i++) print "\t%s" i " =l alloc8 8"
  print "\t%v0 =l extsw %n"
  for (i = 0; i < 4000; i++) print "\tstorel %v" i ", %s" i "\n\t%l" i " =l loadl %s" i "\n\t%v" i + 1 " =l add %l" i ", " i % 7
  print "\tjnz %n, @more, @end\n@more\n\t%m =w sub %n, 1\n\t%r =w call $deep(w %m)\n\tret %r\n@end\n\t%e =w copy %v4000\n\tret %e\n}"
}' > "$work/deep.ssa"
echo 'int deep(int); int main(void) { return deep(2000) != 11994; }' > "$work/deep.c"
if "$work/pathb-cg" -o "$work/deep.s" "$work/deep.ssa" && cc -o "$work/deep" "$work/deep.c" "$work/deep.s" && (ulimit -s 8192; "$work/deep"); then
  echo "ok temporaries in memory: small frames"
else echo "FAIL temporaries in memory: large frames"; fail=1; fi

fuzz() {
  local p=$work/f$1 opt   # (every other one with an option that changes frames, addresses or registers)
  case $(($1 % 8)) in 1) opt="-G strong" ;; 3) opt="-G all" ;; 5) opt=-n ;; 7) opt=-A ;; 2) opt=-V ;; 6) opt="-V $avx" ;; *) opt= ;; esac
  ruby tests/pathb-cg/fuzz.rb "$1" 8 "$p" && reference "$p" && "$work/pathb-cg" $opt -o "$p.x.s" "$p.il" &&
    cc -w -no-pie -o "$p.x" "$p.c" "$p.x.s" -lstdc++ || { echo "FAIL seed $1"; return; }
  timeout 20 "$p.x" > "$p.xo" 2> /dev/null; echo "status $?" >> "$p.xo"
  if cmp -s "$p.ro" "$p.xo"; then echo "ok seed $1"; else echo "FAIL seed $1"; diff "$p.ro" "$p.xo" | head -6; fi
  rm -f "$p".*
}
export -f fuzz
from=${PATHB_CG_SEED:-1}
seq "$from" $((from + ${PATHB_CG_FUZZ:-200} - 1)) |
  xargs -P "$jobs" -I{} bash -c 'fuzz "$1" > "$work/fuzz.$1" 2>&1' _ {}
cat "$work"/fuzz.* > "$work/fuzz"; result "random functions" "$work/fuzz"

# the calling convention: the same signatures compiled by this, twice, and by the C compiler, which call each other
abi() {
  local p=$work/a$1
  ruby tests/pathb-cg/abi.rb "$1" 10 "$p" && "$work/pathb-cg" -o "$p.x1.s" "$p.il" && "$work/pathb-cg" -o "$p.x2.s" "$p.2.il" &&
    cc -O1 -w -no-pie -o "$p.x" "$p.c" "$p.x1.s" "$p.x2.s" && timeout 20 "$p.x" > "$p.o" || { echo "FAIL seed $1"; head -5 "$p.o"; return; }
  echo "ok seed $1"
  rm -f "$p".*
}
export -f abi
seq "$from" $((from + ${PATHB_CG_FUZZ:-200} / 5 - 1)) | xargs -P "$jobs" -I{} bash -c 'abi "$1" > "$work/abi.$1" 2>&1' _ {}
cat "$work"/abi.* > "$work/abi"; result "random signatures" "$work/abi"

# loops of vectors: what they leave in memory has to be what il-c.rb's scalar loops leave. Most are vectorized. With -Y: behind an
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
  case $(($1 % 8)) in 0) opt="-V -F" ;; 1) opt="-V $avx" exact=exact ;; 2) opt="-V -F $avx" ;; 3) opt=-V exact=exact ;; 4) opt=-V exact=mixed least=4 ;; 5) opt="-V $avx" exact=mixed least=4 ;; 6) opt=-V exact=straight least=12 ;; *) opt="-V $avx" exact=straight least=12 ;; esac   # (straight: 14 with some seeds)
  [ -z "${pixels-}" ] || { exact=pixels least=8; case $(($1 % 4)) in 0) opt="-V -M" ;; 1) opt="-V -M $avx" ;; 2) opt="-V -Me $avx" ;; *) opt=-V ;; esac; }
  ruby tests/pathb-cg/loops.rb "$1" 40 $exact > "$p.il" && reference "$p" && "$work/pathb-cg" $opt -o "$p.x.s" "$p.il" &&
    cc -no-pie -o "$p.x" "$p.x.s" -lm || { echo "FAIL seed $1"; return; }
  timeout 20 "$p.x" > "$p.xo"; echo "status $?" >> "$p.xo"
  n=$(grep -c 'movups %[xy]mm\|pshufd \$238\|vpmaskmov' "$p.x.s")
  if ! cmp -s "$p.ro" "$p.xo"; then echo "FAIL seed $1"; diff "$p.ro" "$p.xo" | head -6
  elif ! awk -f "$work/dirty.awk" "$p.x.s" > "$p.w"; then echo "FAIL seed $1: no vzeroupper"; head -3 "$p.w"
  elif [ -n "$as" ] && ! "$as" -o "$p.o" "$p.x.s" 2> "$p.w"; then echo "FAIL seed $1: qbe-as"; head -3 "$p.w"
  elif [ "$n" -lt "$least" ]; then echo "FAIL seed $1: only $n vector stores and sums"
  else echo "ok seed $1"; fi
  rm -f "$p".*
}
export -f loops
# (7052 and 7116: a w value stored as 8 bytes, whose extension the optimizer took away; the lanes have to be widened for it)
{ seq "$from" $((from + ${PATHB_CG_FUZZ:-200} / 5 - 1)); printf '7052\n7116\n'; } | sort -un | xargs -P "$jobs" -I{} bash -c 'loops "$1" > "$work/loops.$1" 2>&1' _ {}
cat "$work"/loops.* > "$work/loops"; result "random loops" "$work/loops"
seq "$from" $((from + ${PATHB_CG_FUZZ:-200} / 5 - 1)) | pixels=1 xargs -P "$jobs" -I{} bash -c 'loops "$1" > "$work/pixels.$1" 2>&1' _ {}
cat "$work"/pixels.* > "$work/pixels"; result "random loops over pixels" "$work/pixels"
# -Yd: a loop that gains from vectors of 32 bytes has them behind a test of __pathb_avx2, and vectors of 16 bytes behind those, which
# run where it is 0 and take what the wide ones leave. The same memory with a strong definition that is 1 (on a processor with AVX2)
# and with the object's own weak one, which is 0; no instruction of AVX on the way of the second (it runs: the test is that).
echo 'int __pathb_avx2 = 1;' > "$work/avx2.c" && cc -c -o "$work/avx2.o" "$work/avx2.c" || exit 1
dloops() {
  local p=$work/d$1 opt exact= x
  case $(($1 % 5)) in 0) opt="-V -Yd -F" ;; 1) opt="-V -Yd" exact=exact ;; 2) opt="-V -Yd" exact=mixed ;; 3) opt="-V -Yd" exact=straight ;; *) opt="-V -Yd -M" exact=pixels ;; esac
  ruby tests/pathb-cg/loops.rb "$1" 40 $exact > "$p.il" && reference "$p" && "$work/pathb-cg" $opt -o "$p.x.s" "$p.il" &&
    cc -no-pie -o "$p.x0" "$p.x.s" -lm && cc -no-pie -o "$p.x1" "$p.x.s" "$work/avx2.o" -lm || { echo "FAIL seed $1"; return; }
  for x in 0 ${avx:+1}; do
    timeout 20 "$p.x$x" > "$p.xo"; echo "status $?" >> "$p.xo"
    cmp -s "$p.ro" "$p.xo" || { echo "FAIL seed $1 with __pathb_avx2 $x"; diff "$p.ro" "$p.xo" | head -6; return; }
  done
  if ! awk -f "$work/dirty.awk" "$p.x.s" > "$p.w"; then echo "FAIL seed $1: no vzeroupper"; head -3 "$p.w"
  elif [ -n "$as" ] && ! "$as" -o "$p.o" "$p.x.s" 2> "$p.w"; then echo "FAIL seed $1: qbe-as"; head -3 "$p.w"
  elif [ "$exact" != straight ] && ! grep -q '__pathb_avx2(%rip)' "$p.x.s"; then echo "FAIL seed $1: no loop tests __pathb_avx2"
  else echo "ok seed $1"; fi
  rm -f "$p".*
}
export -f dloops
{ seq "$from" $((from + ${PATHB_CG_FUZZ:-200} / 5 - 1)); printf '7052\n7072\n'; } | sort -un | xargs -P "$jobs" -I{} bash -c 'dloops "$1" > "$work/dloops.$1" 2>&1' _ {}
cat "$work"/dloops.* > "$work/dloops"; result "random loops with -Yd" "$work/dloops"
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
  for o in "" "-G strong" "-G all" -n -A -S -z; do
    "$work/pathb-cg" $o -o "$work/opt.s" "$work/opt.il" && cc -no-pie -w -o "$work/opt" "$work/opt.c" "$work/opt.s" && "$work/opt" 24 || { echo "FAIL $o"; continue; }
    case $o in
      -G*) out=$( ("$work/opt" 28) 2>&1); [ $? = 134 ] && grep -q smashing <<<"$out" ;;
      -n) ! grep -q xmm "$work/opt.s" ;;
      -A) grep -q 'movq \$there, ' "$work/opt.s" && grep -q 'movq \$far, ' "$work/opt.s" && ! grep -q GOTPCREL "$work/opt.s" ;;
      -S) ! grep -q 'jmp next' "$work/opt.s" && grep -q 'callq next' "$work/opt.s" ;;
      -z) ! grep -q 'p2align 4' "$work/opt.s" ;;
      "") grep -q 'jmp next' "$work/opt.s" && grep -q 'p2align 4' "$work/opt.s" ;;
    esac && echo "ok $o" || echo "FAIL $o: ${out-}"
  done
  # -z: straight-line non-pow2 div keeps idiv, loop div still expands to magic multiply, -z -V skips loop vectorization
  printf 'export function w $d0(w %%x) {\n@s\n\t%%q =w div %%x, 10\n\tret %%q\n}\n' > "$work/div0.il"
  "$work/pathb-cg" -z -o "$work/div0z.s" "$work/div0.il" && "$work/pathb-cg" -o "$work/div0o.s" "$work/div0.il" &&
    grep -q 'idivl' "$work/div0z.s" && ! grep -q 'idivl' "$work/div0o.s" && echo "ok -z div0" || echo "FAIL -z div0"
  printf 'export function w $d1(w %%x, w %%n) {\n@s\n\tjmp @h\n@h\n\t%%i =w phi @s 0, @h %%j\n\t%%a =w phi @s %%x, @h %%q\n\t%%q =w div %%a, 10\n\t%%j =w add %%i, 1\n\t%%c =w csltw %%j, %%n\n\tjnz %%c, @h, @e\n@e\n\tret %%q\n}\n' > "$work/div1.il"
  "$work/pathb-cg" -z -o "$work/div1z.s" "$work/div1.il" && ! grep -q 'idivl' "$work/div1z.s" && echo "ok -z div1" || echo "FAIL -z div1"
  # -N: the null check goes before a load that is used and before a store, not before a call, another page or a load that nothing uses
  local f
  for f in "gone %v =w loadsw %q|%q 16|ret %v" "gone storew 1, %q|%q 4092|ret 0" "gone %u =w vloadub %q|%q 0|ret 0" "stays storew 1, %q|%q 4096|ret 0" \
    "stays %v =w loadsw %q|%q 16|ret 0" "stays call \$g()|%q 0|ret 0"; do
    printf 'export function w $f(l %%p) {\n@s\n\t%%c =w ceql %%p, 0\n\tjnz %%c, @t, @g\n@t\n\tcall $pathb_check(w 1, w 5)\n\thlt\n@g\n\t%s =l add %%p, %s\n\t%s\n\t%s\n}\n' \
      %q "$(cut -d'|' -f2 <<<"$f" | cut -d' ' -f2)" "$(cut -d'|' -f1 <<<"${f#* }")" "$(cut -d'|' -f3 <<<"$f")" > "$work/null.il"
    "$work/pathb-cg" -N -o "$work/null.s" "$work/null.il" && "$work/pathb-cg" -o "$work/kept.s" "$work/null.il" && grep -q pathb_check "$work/kept.s" &&
      case $f in gone*) ! grep -q pathb_check "$work/null.s" ;; *) grep -q pathb_check "$work/null.s" ;; esac && echo "ok -N $f" || echo "FAIL -N $f"
  done
}
options > "$work/options" 2>&1; result "options" "$work/options"

# the text of data
data() {
  cat > "$work/data.il" <<'EOF'
data $a = { w 1 -2 s_1.5, d d_-2.25, b "x\"y\n" 0 255, h -1 }
export thread data $t = align 32 { z 100 }
section "my.sec" "aw" data $s = { l $a+8 $"q u", z 3, z 5, b -1, z 2 }
common data $c = align 4 { z 12 }
thread data $u = { l -9223372036854775808 }
EOF
  "$cg" "$work/data.il" | grep -v GNU-stack > "$work/data.x"
  cmp tests/pathb-cg/data.out "$work/data.x" && echo "ok data" || { echo "FAIL data"; diff tests/pathb-cg/data.out "$work/data.x"; }
}
data > "$work/data" 2>&1; result "data" "$work/data"

# a landing pad has the variables as they are at the call that throws, also those in slots (promote.cpp)
cat > "$work/pad.il" <<'EOF'
export function w $f(w %a) {
@start
	ehtype 1 0
	%v =l alloc4 4
	storew 1, %v
	jmp @one
@one
	ehunwind @pad
	call $may(w 0)
	storew 2, %v
	call $may(w %a)
	storew 3, %v
	call $may(w 5)
	%r =w loadw %v
	ret %r
@pad
	ehpad 0 1
	%p =l ehptr
	%q =l call $__cxa_begin_catch(l %p)
	call $__cxa_end_catch()
	%s =w loadw %v
	%s1 =w mul %s, 100
	ret %s1
}
EOF
printf 'extern "C" int f(int); static int n;\nextern "C" void may(int x) { if (x == 1 || (x == 5 && n)) throw x; }\n%s\n' \
  'int main() { int a = f(0), b = f(1); n = 1; return !(a == 3 && b == 200 && f(0) == 300); }' > "$work/pad.cpp"
if "$cg" -o "$work/pad.s" "$work/pad.il" && c++ -o "$work/pad" "$work/pad.cpp" "$work/pad.s" && "$work/pad"; then echo "ok slots in a landing pad"
else echo "FAIL slots in a landing pad"; fail=1; fi

# what a loop computes from values made before it is computed before it (hoist, opt.cpp): the product leaves both loops; a division does
# not, which would fail where the loop runs no time
cat > "$work/hoist.il" <<'EOF'
export function l $sum(l %a, l %b, l %n, l %d) {
@start
	jmp @outer
@outer
	%i =l phi @start 0, @next %i1
	%t =l phi @start 0, @next %t2
	jmp @inner
@inner
	%j =l phi @outer 0, @inner %j1
	%s =l phi @outer %t, @inner %s1
	%x =l mul %a, %b
	%y =l add %x, %i
	%z =l add %y, %j
	%s1 =l add %s, %z
	%j1 =l add %j, 1
	%c =w csltl %j1, %n
	jnz %c, @inner, @next
@next
	%t2 =l copy %s1
	%i1 =l add %i, 1
	%e =w csltl %i1, %n
	jnz %e, @outer, @end
@end
	ret %t2
}
export function l $quot(l %a, l %d, l %n) {
@start
	jmp @test
@test
	%i =l phi @start 0, @body %i1
	%s =l phi @start 0, @body %s1
	%c =w csltl %i, %n
	jnz %c, @body, @end
@body
	%q =l div %a, %d
	%s1 =l add %s, %q
	%i1 =l add %i, 1
	jmp @test
@end
	ret %s
}
EOF
echo 'long sum(long, long, long, long), quot(long, long, long); int main(void) { return !(sum(3, 5, 4, 0) == 4 * 4 * 15 + 2 * 4 * 6 && quot(1, 0, 0) == 0 && quot(12, 4, 3) == 9); }' > "$work/hoist.c"
if "$cg" -o "$work/hoist.s" "$work/hoist.il" && cc -o "$work/hoist" "$work/hoist.c" "$work/hoist.s" && "$work/hoist" &&
   [ "$(awk '/^sum:/ { f = 1 } f && /imulq/ { m = NR } f && /^\.Lxbb/ && !l { l = NR } /^quot:/ { f = 0 } END { print m < l }' "$work/hoist.s")" = 1 ]; then echo "ok hoisting out of loops"
else echo "FAIL hoisting out of loops"; fail=1; fi

# a product of the loop's count becomes a count of its own (reduce, opt.cpp): a step of 3 words up, a count that goes down, one of 32 bits
# that wraps, and a first value that is not a number
cat > "$work/reduce.il" <<'EOF'
export function l $up(l %p, l %j, l %n) {
@start
	jmp @loop
@loop
	%i =l phi @start 0, @loop %i1
	%s =l phi @start 0, @loop %s1
	%a =l mul %i, 3
	%b =l add %a, %j
	%c =l mul %b, 8
	%q =l add %p, %c
	%v =l loadl %q
	%s1 =l add %s, %v
	%i1 =l add %i, 1
	%t =w csltl %i1, %n
	jnz %t, @loop, @end
@end
	ret %s1
}
export function l $down(l %p, l %first) {
@start
	jmp @loop
@loop
	%i =l phi @start %first, @loop %i1
	%s =l phi @start 0, @loop %s1
	%a =l shl %i, 4
	%b =l sub %a, 8
	%q =l add %p, %b
	%v =l loadl %q
	%w =l sub %v, 1
	%s1 =l add %s, %w
	%i1 =l sub %i, 1
	%t =w csgtl %i1, 0
	jnz %t, @loop, @end
@end
	ret %s1
}
export function w $wrap(w %k, w %n) {
@start
	jmp @loop
@loop
	%i =w phi @start 0, @loop %i1
	%s =w phi @start 0, @loop %s1
	%a =w mul %i, 1000000007
	%b =w add %a, %k
	%c =w neg %b
	%d =w xor %c, %s
	%s1 =w add %d, %i
	%i1 =w add %i, 5
	%t =w csltw %i1, %n
	jnz %t, @loop, @end
@end
	ret %s1
}
EOF
cat > "$work/reduce.c" <<'EOF'
long up(long *, long, long), down(long *, long);
unsigned wrap(unsigned, unsigned);
int main(void) {
  long a[64], s = 0, d = 0;
  unsigned w = 0;
  for (int i = 0; i < 64; i++) a[i] = i * i - 7 * i + 3;
  for (long i = 0; i < 9; i++) s += a[i * 3 + 5];
  for (long i = 20; i > 0; i--) d += a[2 * i - 1] - 1;
  for (unsigned i = 0; (int)i < 1000; i += 5) w = (-(i * 1000000007u + 12345u) ^ w) + i;
  return !(up(a, 5, 9) == s && down(a, 20) == d && wrap(12345, 1000) == w);
}
EOF
if "$cg" -o "$work/reduce.s" "$work/reduce.il" && cc -o "$work/reduce" "$work/reduce.c" "$work/reduce.s" && "$work/reduce" &&
   [ "$(awk '/^\.Lxbb/ { l = 1 } /^\.text/ || /^\.globl/ { l = 0 } l && /imul|shlq|leaq.*, [248]\)/ { n++ } /^\tj[a-z]+ \.Lxbb/ { l = 0 } END { print n + 0 }' "$work/reduce.s")" = 0 ]; then echo "ok counts for products in loops"
else echo "FAIL counts for products in loops"; fail=1; fi

# jump threading (jumpthread, opt.cpp): redirects unconditional predecessors through pure Jnz blocks
# whose Phi (or Cmp on Phi) is known along the incoming edge, eliminating the redundant branch
cat > "$work/jthread.il" <<'EOF'
export function w $jt_phi(w %x, l %p) {
@start
	%c =w csgtw %x, 0
	jnz %c, @pos, @neg
@pos
	storew 1, %p
	jmp @join
@neg
	storew 2, %p
	jmp @join
@join
	%flag =w phi @pos 1, @neg 0
	jnz %flag, @then, @else
@then
	ret 111
@else
	ret 222
}
export function w $jt_cmp(w %x, w %y) {
@start
	jnz %x, @fast, @slow
@fast
	jmp @check
@slow
	jmp @check
@check
	%v =w phi @fast 42, @slow %y
	%eq =w ceqw %v, 42
	jnz %eq, @hit, @miss
@hit
	%out =w phi @check 100
	ret %out
@miss
	ret 200
}
export function w $jt_phi_val(w %x, w %y) {
@start
	%c0 =w ceqw %x, 0
	jnz %c0, @direct, @branch
@direct
	jmp @hit
@branch
	%c1 =w csgtw %x, 0
	jnz %c1, @pos, @neg
@pos
	jmp @join
@neg
	jmp @join
@join
	%flag =w phi @pos 1, @neg %y
	%val =w phi @pos 77, @neg %x
	jnz %flag, @hit, @miss
@hit
	%res =w phi @direct 10, @join %val
	ret %res
@miss
	ret 99
}
EOF
cat > "$work/jthread.c" <<'EOF'
int jt_phi(int, int *), jt_cmp(int, int), jt_phi_val(int, int);
int main(void) {
  int m = 0;
  if (jt_phi(5, &m) != 111 || m != 1) return 1;
  if (jt_phi(-3, &m) != 222 || m != 2) return 2;
  if (jt_cmp(1, 0) != 100 || jt_cmp(0, 42) != 100 || jt_cmp(0, 7) != 200) return 3;
  if (jt_phi_val(0, 0) != 10 || jt_phi_val(5, 0) != 77 || jt_phi_val(-4, 1) != -4 || jt_phi_val(-4, 0) != 99) return 4;
  return 0;
}
EOF
if "$cg" -o "$work/jthread.s" "$work/jthread.il" && cc -o "$work/jthread" "$work/jthread.c" "$work/jthread.s" && "$work/jthread" &&
   [ "$(awk '/^jt_phi:/ { f = 1 } /^jt_cmp:/ { f = 0 } f && /^\tj[a-ln-z]+ / { n++ } END { print n + 0 }' "$work/jthread.s")" = 1 ]; then
  echo "ok jump threading"
else echo "FAIL jump threading"; fail=1; fi

# a slot that one way to a block wrote and a call on the other way may have written is read at the end of the call's way only
# (Opt::forward, PartHeld: the read behind the block's branch is a phi); a block marked `rare` goes behind the function's
# others; a branch one of whose ways gives a phi its constant goes where that decides (jumpthread: no constant is made for
# the test), but not where its other way already goes
cat > "$work/partial.il" <<'EOF'
export function l $pl(l %c, l %v, l %g) {
@start
	%s =l alloc8 16
	call $pl_keep(l %s)
	jnz %c, @a, @b
@a
	storel %v, %s
	jmp @j
@b
	call $pl_set(l %s)
	jmp @j
@j
	jnz %g, @u, @w
@u
	%r =l loadl %s
	ret %r
@w
	ret 0
}
export function l $pc(l %c, l %v, l %g) {
@start
	%s =l alloc8 16
	call $pl_keep(l %s)
	jnz %c, @a, @b
@a
	storel %v, %s
	jmp @j
@b
	call $pl_set(l %s)
	jmp @j
@j
	call $pl_bump()
	jnz %g, @u, @w
@u
	%r =l loadl %s
	ret %r
@w
	ret 0
}
export function w $rr(w %x) {
@start
	jnz %x, @hot, @cold
@cold
	rare
	%a =w call $rr_slow(w %x)
	ret %a
@hot
	%b =w add %x, 1
	ret %b
}
export function w $ja(w %x, w %y) {
@start
	jnz %x, @j, @q
@q
	%t =w call $rr_slow(w %y)
	jmp @j
@j
	%p =w phi @start 1, @q %t
	jnz %p, @yes, @no
@yes
	ret 10
@no
	ret 20
}
export function w $jb(w %x, w %y) {
@start
	jnz %y, @s, @q
@q
	%t =w call $rr_slow(w %y)
	jmp @j
@s
	jnz %x, @j, @no
@j
	%p =w phi @s 0, @q %t
	jnz %p, @yes, @no
@yes
	ret 10
@no
	ret 20
}
EOF
cat > "$work/partial.c" <<'EOF'
long *kept;
void pl_keep(long *p) { kept = p; }
void pl_set(long *p) { *p = 77; }
void pl_bump(void) { *kept += 1; }
int rr_slow(int x) { return x - 9; }
long pl(long, long, long), pc(long, long, long);
int rr(int), ja(int, int), jb(int, int);
int main(void) {
  if (pl(1, 30, 1) != 30 || pl(0, 30, 2) != 77 || pl(1, 30, 0) != 0 || pl(0, 30, 0) != 0 || *kept != 77) return 1;
  if (pc(1, 30, 1) != 31 || pc(0, 30, 2) != 78 || pc(1, 30, 0) != 0) return 2;   /* (a call between: the slot is read behind it) */
  if (rr(4) != 5 || rr(0) != -9) return 3;
  if (ja(1, 9) != 10 || ja(0, 9) != 20 || ja(0, 12) != 10) return 4;
  /* (the way that knows the phi goes where the branch's other way already goes: both stay) */
  if (jb(1, 3) != 20 || jb(0, 3) != 20 || jb(1, 0) != 10 || jb(0, 0) != 10) return 5;
  return 0;
}
EOF
if "$cg" -o "$work/partial.s" "$work/partial.il" && cc -o "$work/partial" "$work/partial.c" "$work/partial.s" && "$work/partial" &&
   [ "$(awk '/^pl:/ { f = 1 } /^pc:/ { f = 0 } f && /callq pl_set/ { s = 1; next } f && /movq -[0-9]+\(%rbp\), %r/ { n++; if (s) a++ } { s = 0 } END { print n + 0, a + 0 }' "$work/partial.s")" = "1 1" ] &&
   [ "$(awk '/^rr:/ { f = 1 } /^ja:/ { f = 0 } f && /ret$/ && !r { r = NR } f && /rr_slow/ { c = NR } END { print (r && c > r) ? "last" : "first" }' "$work/partial.s")" = last ] &&
   [ "$(awk '/^ja:/ { f = 1 } /^jb:/ { f = 0 } f && /movl \$1, %e/ { n++ } END { print n + 0 }' "$work/partial.s")" = 0 ]; then
  echo "ok partial loads and rare blocks"
else echo "FAIL partial loads and rare blocks"; fail=1; fi

# the stores to a slot that is the function's own between calls (`own`) wait for what reads them (Opt::delay): one that only a
# rare block reads is made there, one that a marker (`dead`) follows is not made where the slot holds an older value, and
# they are made before a call, a read of a part, an access through a pointer of unknown offset and a loop
cat > "$work/delay.il" <<'EOF'
export function l $ds(l %c, l %v) {
@start
	%s =l alloc8 16
	own %s
	storel %v, %s
	jnz %c, @slow, @fast
@slow
	rare
	%r =l call $dl_get(l %s)
	ret %r
@fast
	ret 1
}
export function l $dd(l %c, l %v) {
@start
	%s =l alloc8 16
	own %s
	storel 7, %s
	%k =l call $dl_get(l %s)
	jnz %c, @n, @z
@n
	storel %v, %s
	dead %s, 8, 4
	%r =l call $dl_get(l %s)
	ret %r
@z
	ret %k
}
export function l $dn(l %c, l %v) {
@start
	%s =l alloc8 16
	own %s
	jnz %c, @n, @z
@n
	storel %v, %s
	dead %s, 8, 4
	%r =l call $dl_get(l %s)
	ret %r
@z
	ret 0
}
export function l $dk(l %v) {
@start
	%s =l alloc8 16
	own %s
	storel %v, %s
	%r =l call $dl_get(l %s)
	storel 3, %s
	ret %r
}
export function l $dov(l %c, l %v) {
@start
	%s =l alloc8 16
	own %s
	storel %v, %s
	jnz %c, @a, @b
@a
	%p =l add %s, 4
	%h =w loadw %p
	%r =l extuw %h
	ret %r
@b
	ret 0
}
export function l $dp(l %i, l %c) {
@start
	%s =l alloc8 16
	own %s
	storel 5, %s
	%q =l add %s, 8
	storel 6, %q
	%p =l add %s, %i
	jnz %c, @w, @r
@w
	storel 9, %p
	%a =l call $dl_get(l %s)
	%b =l call $dl_get(l %q)
	%m =l mul %a, 10
	%t =l add %m, %b
	ret %t
@r
	%x =l loadl %p
	ret %x
}
export function l $dl(l %n) {
@start
	%s =l alloc8 16
	own %s
	storel 0, %s
	jmp @loop
@loop
	%i =l phi @start 0, @loop %j
	%x =l loadl %s
	%y =l add %x, %i
	storel %y, %s
	%j =l add %i, 1
	%g =w csltl %j, %n
	jnz %g, @loop, @out
@out
	%r =l call $dl_get(l %s)
	ret %r
}
export function l $dj(l %c, l %v, l %g) {
@start
	%s =l alloc8 16
	own %s
	storel 4, %s
	jnz %c, @a, @b
@a
	storel %v, %s
	jmp @j
@b
	rare
	call $dl_set(l %s)
	jmp @j
@j
	%x =l loadl %s
	jnz %g, @u, @w
@u
	rare
	%r =l call $dl_get(l %s)
	%t =l add %r, %x
	ret %t
@w
	ret %x
}
EOF
cat > "$work/delay.c" <<'EOF'
long dl_get(long *p) { return *p; }
void dl_set(long *p) { *p = 77; }
long ds(long, long), dd(long, long), dn(long, long), dk(long), dov(long, long), dp(long, long), dl(long), dj(long, long, long);
int main(void) {
  if (ds(1, 30) != 30 || ds(0, 30) != 1) return 1;
  if (dd(1, 30) != 7 || dd(0, 30) != 7) return 2;   /* (the marker: no store is made, and the slot holds what it was filled with) */
  if (dn(1, 30) != 30 || dn(0, 30) != 0) return 3;   /* (nothing was stored there before: the marker does not count) */
  if (dk(30) != 30) return 4;
  if (dov(1, 0x500000007) != 5 || dov(0, 9) != 0) return 5;
  if (dp(0, 1) != 96 || dp(8, 1) != 59 || dp(0, 0) != 5 || dp(8, 0) != 6) return 6;
  if (dl(5) != 10) return 7;
  if (dj(1, 30, 0) != 30 || dj(0, 30, 0) != 77 || dj(1, 30, 1) != 60 || dj(0, 30, 1) != 154) return 8;
  return 0;
}
EOF
if "$cg" -o "$work/delay.s" "$work/delay.il" && cc -o "$work/delay" "$work/delay.c" "$work/delay.s" && "$work/delay" &&
   [ "$(awk '/^ds:/ { f = 1 } /^dd:/ { f = 0 } f && /ret$/ { r++ } f && !r && /, -[0-9]+\(%rbp\)$/ { n++ } f && r && /, -[0-9]+\(%rbp\)$/ { a++ } END { print n + 0, a + 0 }' "$work/delay.s")" = "0 1" ] &&
   [ "$(awk '/^dj:/ { f = 1 } f && /ret$/ { r++ } f && !r && /, -[0-9]+\(%rbp\)$/ { n++ } END { print n + 0 }' "$work/delay.s")" = 0 ]; then
  echo "ok delayed stores"
else echo "FAIL delayed stores"; fail=1; fi
if printf 'export function w $f(l %%p) {\n@start\n\town 5\n\tret 0\n}\n' > "$work/own.il" && ! "$cg" -o /dev/null "$work/own.il" 2> /dev/null; then echo "ok own of a constant is refused"
else echo "FAIL own of a constant"; fail=1; fi

# a loop's test that is read again behind the loop (rotate_ivsr, opt.cpp): the search of a list that asks at its end whether it found something
# (jump threading takes the && of its condition away, which leaves the test of the pointer alone in the loop's head)
cat > "$work/rotuse.il" <<'EOF'
export function w $find(l %r, l %t, w %on) {
@start
	jnz %on, @init, @none
@init
	%p0 =l loadl %r
	jmp @head
@head
	%p =l phi @init %p0, @next %q
	%c =w cnel %p, 0
	jnz %c, @body, @no
@body
	%k =l add %p, 8
	%tok =l loadl %k
	%d =w cnel %tok, %t
	jmp @both
@no
	jmp @both
@both
	%b =w phi @body %d, @no 0
	jnz %b, @next, @end
@next
	%q =l loadl %p
	jmp @head
@end
	%e =w cnel %p, 0
	jnz %e, @found, @none
@found
	ret 1
@none
	ret 2
}
EOF
cat > "$work/rotuse.c" <<'EOF'
struct F { struct F *parent; void *token; };
int find(struct F **, void *, int);
int main(void) {
  int k[3];
  struct F a = {0, &k[0]}, b = {&a, &k[1]}, *r = &b, *e = 0;
  if (find(&r, &k[0], 1) != 1 || find(&r, &k[1], 1) != 1) return 1;
  if (find(&r, &k[2], 1) != 2 || find(&e, &k[0], 1) != 2) return 2;
  return find(&r, &k[0], 0) != 2;
}
EOF
if "$cg" -o "$work/rotuse.s" "$work/rotuse.il" && cc -o "$work/rotuse" "$work/rotuse.c" "$work/rotuse.s" && "$work/rotuse"; then
  echo "ok a loop's test that is read behind it"
else echo "FAIL a loop's test that is read behind it"; fail=1; fi

# extensions of a half or a byte that only an extension, or a store of as few bytes, looks behind (lowbits, opt.cpp) go; the others stay
cat > "$work/lowbits.il" <<'EOF'
export function w $sums(w %a, w %b, w %c) {
@start
	%t =w add %a, %b
	%x =w extsh %t
	%u =w add %x, %c
	%y =w extsh %u
	ret %y
}
export function w $kept(w %a, w %b) {
@start
	%t =w add %a, %b
	%x =w extsb %t
	%y =w sar %x, 1
	ret %y
}
export function w $mixed(w %a, w %b, l %p) {
@start
	%t =w add %a, %b
	%x =w extub %t
	%u =w mul %x, 3
	storeb %u, %p
	%v =w extsh %u
	ret %v
}
EOF
cat > "$work/lowbits.c" <<'EOF'
int sums(int, int, int), kept(int, int), mixed(int, int, unsigned char *);
int main(void) {
  for (int a = -70000; a < 70000; a += 331)
    for (int b = -700; b < 70000; b += 977) {
      unsigned char p;
      if (sums(a, b, 40000) != (short)((short)(a + b) + 40000)) return 1;
      if (kept(a, b) != (signed char)(a + b) >> 1) return 2;
      if (mixed(a, b, &p) != (short)((unsigned char)(a + b) * 3) || p != (unsigned char)((unsigned char)(a + b) * 3)) return 3;
    }
  return 0;
}
EOF
if "$cg" -o "$work/lowbits.s" "$work/lowbits.il" && cc -o "$work/lowbits" "$work/lowbits.c" "$work/lowbits.s" && "$work/lowbits" &&
   [ "$(awk '/^sums:/ { f = 1 } /^kept:/ { f = 0 } f && /movs[wb]l|movswq/ { n++ } END { print n + 0 }' "$work/lowbits.s")" = 1 ]; then
  echo "ok extensions that nothing looks behind"
else echo "FAIL extensions that nothing looks behind"; fail=1; awk '/^sums:/,/ret/' "$work/lowbits.s"; fi

# checks of indexes that are shown to hold go (boundschecks, opt.cpp); every access that is out of its array still ends the program
if [ "$(uname -s)-$(uname -m)" = Linux-x86_64 ]; then
  if NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -std=gnu11 -O3 tests/pathb-cg/bounds.c -o "$work/bounds" >"$work/bounds.log" 2>&1; then
    bad=
    while read -r want name args; do
      # shellcheck disable=SC2086
      got=$( ("$work/bounds" "$name" $args) 2>/dev/null) || got=trap
      [ "$got" = "$want" ] || bad="$bad $name($args)=$got"
    done <<'EOF'
55 upto 10
trap upto 11
trap le10
55 lt10
55 from 0
trap from -1
55 down -1
trap down -2
55 uns 10
trap uns 11
10 mask 9
trap mask 10
trap mask -1
8 mask7 -1
9 scaled 2
trap scaled 3
trap mins 20 0
55 mins 10 0
55 mins 30 20
45 mins9 50
0 mins9 -5
45 maxs 5
trap maxs 11
22 step3 10
trap step3 13
0 shifts 100 3
trap shifts 100 4
-1 shift3 -256 -1
55 two 10
trap two 11
EOF
    if [ -z "$bad" ]; then echo "ok index checks"; else echo "FAIL index checks:$bad"; fail=1; fi
  else echo "FAIL index checks: build"; fail=1; tail -5 "$work/bounds.log"; fi
fi

# the gathers of the image filters' C (host_image.rb): values, tails and no read outside an object's pages
if grep -qw avx2 /proc/cpuinfo; then
  ruby -e 'require "./scripts/uopgen/targets/host_image"; puts UopGen::HostImage::PRELUDE' > "$work/take.h"
  got=$(NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -std=gnu11 -O3 -mavx2 -I "$work" tests/pathb-cg/take.c -o "$work/take" 2>"$work/take.log" && "$work/take")
  if [ "$got" = ok ] && objdump -d "$work/take" | grep -q vpgatherdd; then echo "ok the gathers of byte reads"
  else echo "FAIL the gathers of byte reads: $got"; tail -5 "$work/take.log"; fail=1; fi
  got=$(NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -std=gnu11 -O3 -mavx2 -I "$work" tests/pathb-cg/words.c -o "$work/words" 2>"$work/words.log" && "$work/words")
  if [ "$got" = ok ] && objdump -d "$work/words" | grep -q vpgatherdd; then echo "ok the gathers of table reads and the choices for fmin and fmax"
  else echo "FAIL the gathers of table reads: $got"; tail -5 "$work/words.log"; fail=1; fi
fi
# rint, floor, ceil and trunc as instructions, and the conversions of the image filters' generator (host_image.rb) in vector
# loops; one that is not held in its range still ends the program
if grep -qw avx2 /proc/cpuinfo; then
  got=$(NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -std=gnu11 -O3 -mavx2 -fopt-info-vec-all -I "$work" tests/pathb-cg/rounds.c -lm -o "$work/rounds" 2>"$work/rounds.log" && "$work/rounds")
  n=$(grep -cE "(v_[a-z]+|heldf?): loop vectorized" "$work/rounds.log")
  for x in nan inf 2147483648 -2147483649; do ("$work/rounds" trap "$x") >/dev/null 2>&1 && got="$got, no trap for $x"; done
  [ "$("$work/rounds" trap -2147483648.5)" = -2147483648 ] || got="$got, -2147483648.5"
  if [ "$got" = ok ] && [ "$n" = 10 ] && objdump -d "$work/rounds" | grep -q vroundpd; then echo "ok rounding and held conversions"
  else echo "FAIL rounding and held conversions: $got ($n loops)"; fail=1; grep -E "v_|held" "$work/rounds.log"; fi
fi
# local arrays are apart without a test, and one whose address goes nowhere else also from what parameters point into (own:
# more pairs than are tested, so it is a vector loop only with that); pointers into one of them from memory are still compared
if [ "$(uname -s)-$(uname -m)" = Linux-x86_64 ]; then
  got=$(NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -std=gnu11 -O3 -fopt-info-vec-all tests/pathb-cg/apart.c -o "$work/apart" 2>"$work/apart.log" && "$work/apart")
  if [ "$got" = "-1863605760 1463877761 1463877761 1355953408 1463877761" ] && grep -q "own: loop vectorized" "$work/apart.log"; then echo "ok overlapping arrays"
  else echo "FAIL overlapping arrays: $got"; fail=1; grep own "$work/apart.log"; fi
fi

# min and then max whose result is not used leaves no branches, so the loop is a vector loop (opt.cpp: jumpthread)
if [ "$(uname -s)-$(uname -m)" = Linux-x86_64 ]; then
  got=$(NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -std=gnu11 -O3 -fopt-info-vec-all tests/pathb-cg/clamp.c -o "$work/clamp" 2>"$work/clamp.log" && "$work/clamp")
  if [ "$got" = ok ] && grep -q "unused: loop vectorized" "$work/clamp.log"; then echo "ok the clamps of integers"
  else echo "FAIL the clamps of integers: $got"; fail=1; grep unused "$work/clamp.log"; fi
fi

# a small loop does not cross from one 64-byte line to the next, wherever the code before it ends (tight, x64-emit.cpp)
for k in $(seq 0 15); do
  echo "export function l \$near$k(l %p, l %n) {"; echo "@start"
  for i in $(seq 1 $k); do echo "	storel $i, %p"; done
  printf '\tjmp @loop\n@loop\n\t%%i =l phi @start 0, @loop %%i1\n\t%%s =l phi @start 0, @loop %%s1\n\t%%a =l mul %%i, 8\n\t%%q =l add %%p, %%a\n\t%%v =l loadl %%q\n\t%%w =l xor %%v, %%i\n'
  printf '\t%%x =l mul %%w, 1000\n\t%%s1 =l add %%s, %%x\n\t%%i1 =l add %%i, 1\n\t%%c =w csltl %%i1, %%n\n\tjnz %%c, @loop, @end\n@end\n\tret %%s1\n}\n'
done > "$work/near.il"
"$cg" -o "$work/near.s" "$work/near.il" && cc -c -o "$work/near.o" "$work/near.s" &&
  objdump -d "$work/near.o" | ruby -ne 'BEGIN { n = bad = 0 }
    if $_ =~ /^\s*(\h+):.*\tj[a-z]+\s+(\h+)/ && $2.hex < $1.hex then n += 1; bad += 1 if $2.hex / 64 != ($1.hex + 1) / 64 end
    END { puts "#{n} #{bad}" }' > "$work/near"
if [ "$(cat "$work/near")" = "16 0" ]; then echo "ok small loops in one line"; else echo "FAIL small loops in one line: $(cat "$work/near")"; fail=1; fi

# forms of the exception tables that the emitter does not write
pads() {
  local o
  for o in "" -U "-G all" -n; do
    "$cg" $o -o "$work/pads.s" tests/pathb-cg/pads.il && c++ -no-pie -w -o "$work/pads" tests/pathb-cg/pads.cpp "$work/pads.s" &&
      "$work/pads" > "$work/pads.o" 2>&1; diff "$work/pads.o" tests/pathb-cg/pads.out && echo "ok pads $o" || echo "FAIL pads $o"
  done
}
pads > "$work/pads.log" 2>&1; result "landing pads" "$work/pads.log"

# what is not the IL: a message with the line, and no output
bad() { # LINE MESSAGE TEXT (with \n and \t)
  printf "$3" > "$work/bad.il"; rm -f "$work/bad.s"
  if "$cg" ${4-} -o "$work/bad.s" "$work/bad.il" 2> "$work/bad.err" || [ -e "$work/bad.s" ] || ! grep -q "^pathb-cg: $work/bad.il:$1: .*$2" "$work/bad.err"; then echo "FAIL $2 ($3): $(cat "$work/bad.err")"
  else echo "ok $2"; fi
}
{
  f='function w $f(w %%a, d %%x) {\n@s\n'
  bad 1 "data, type or function expected" 'dat $a = { w 1 }\n'
  bad 2 "invalid size specifier q" 'data $a = {\n q 1 }\n'
  bad 1 "only one section" 'section "a" section "b" data $a = { w 1 }\n'
  bad 1 "only data and functions" 'export type :a = { w }\n'
  bad 1 "only data may be thread-local" 'thread function $f() {\n@s\n ret\n}\n'
  bad 1 "strings only supported" 'data $a = { w "a" }\n'
  bad 1 "invalid alignment" 'data $a = align 3 { w 1 }\n'
  bad 1 "unterminated string" 'data $a = { b "a }\n'
  bad 3 "undefined type :b" 'type :a = { w }\n\nfunction $f(:b %%x) {\n@s\n ret\n}\n'
  bad 5 "a value of 2 GB or more" 'type :a = align 1 { 9223372036854775807 }\ntype :b = { w, l 9223372036854775807, :a 3 }\nfunction $f(l %%x) {\n@s\n call $g(:b %%x)\n ret\n}\n'
  bad 1 "dark types need alignment" 'type :a = { 8 }\n'
  bad 3 "unknown keyword frob" "$f"' %%b =w frob %%a\n ret %%b\n}\n'
  bad 3 "%b has no definition" "$f"' ret %%b\n}\n'
  bad 3 "%x of class d is used as one of class w" "$f"' ret %%x\n}\n'
  bad 4 "definitions of several classes for %a" "$f"' %%b =w add %%a, 1\n %%a =d copy %%x\n ret %%b\n}\n'
  bad 3 "rem has no result of class d" "$f"' %%b =d rem %%x, %%x\n ret 0\n}\n'
  bad 3 "invalid floating point constant" "$f"' %%b =d add %%x, d_1.5e\n ret 0\n}\n'
  bad 3 "invalid blit size" "$f"' blit $a, $b, -1\n ret 0\n}\n'
  bad 3 "the end of the line expected" "$f"' ret 0 1\n}\n'
  bad 4 "a label expected" "$f"' ret 0\n ret 1\n}\n'
  bad 4 "the last block has no jump" "$f"' %%b =w add %%a, 1\n}\n'
  bad 3 "@t is not defined" "$f"' jmp @t\n}\n'
  bad 3 "a jump to the first block" "$f"' jmp @s\n}\n'
  bad 5 "a block defined twice" "$f"' jmp @t\n@t\n@t\n ret 0\n}\n'
  bad 4 "a phi that is not at the start" "$f"' %%b =w copy 1\n %%c =w phi\n ret 0\n}\n'
  bad 5 "a phi without an operand for each" "$f"' jnz %%a, @t, @u\n@t\n %%c =w phi\n ret %%c\n@u\n ret 0\n}\n'
  bad 5 "for a block that does not jump" "$f"' jmp @t\n@t\n %%c =w phi @t 1\n ret %%c\n}\n'
  bad 5 "two operands of a phi" "$f"' jmp @t\n@t\n %%c =w phi @s 1, @s 2\n ret %%c\n}\n'
  bad 3 "a variadic call with an environment" "$f"' call $g(env $a, w 1, ...)\n ret 0\n}\n'
  bad 3 "environment arguments are not supported on i386" "$f"' call $g(env $a, w 1)\n ret 0\n}\n' "-t i386"
  bad 4 "a jump to the landing pad @p" "$f"' call $g()\n jmp @p\n@p\n ehpad 1\n ret 0\n}\n'
  bad 3 "@p, which is no landing pad" "$f"' ehunwind @p\n call $g()\n ret 0\n@p\n ret 1\n}\n'
  bad 5 "@t is no landing pad" "$f"' jmp @t\n@t\n %%p =l ehptr\n ret 0\n}\n'
  bad 6 "@eh.lp together with" "$f"' ehnoexcept\n call $g()\n ret 0\n@eh.lp\n ret 0\n}\n'
  bad 1 "a function without a block" 'function $f() { }\n'
  bad 5 "} expected" "$f"' ret 0\n@t\n'
} > "$work/bad" 2>&1; result "errors" "$work/bad"
usage() { # STATUS PATTERN ARGUMENTS...
  local st=$1 p=$2; shift 2
  "$cg" "$@" < /dev/null > "$work/use" 2>&1; [ $? = "$st" ] && grep -q -- "$p" "$work/use" && echo "ok $*" || { echo "FAIL $*"; head -3 "$work/use"; }
}
{ usage 0 'amd64_sysv (default)' -h; usage 0 '^amd64_sysv$' -t '?'; usage 1 "unknown target 'vax'" -t vax; usage 1 'unknown option -d' -d P; usage 1 'needs an i386 target' -m16
  usage 1 "invalid thread count '0'" -j 0; usage 1 "cannot read '/none'" /none; usage 1 'not supported for target' -t csky --obj; } > "$work/usage"; result "the command line" "$work/usage"

# direct object emission (--obj / -c): identical to pathb-cg -o a.s && qbe-as -o b.o a.s, and links & runs
if "$cg" --obj -o "$work/obj_a.o" "$work/hoist.il" && "$cg" -o "$work/obj_a.s" "$work/hoist.il" &&
   { [ -z "$as" ] || { "$as" -o "$work/obj_b.o" "$work/obj_a.s" && cmp -s "$work/obj_a.o" "$work/obj_b.o"; }; } &&
   cc -o "$work/obj_run" "$work/hoist.c" "$work/obj_a.o" && "$work/obj_run" &&
   "$cg" -c -o "$work/obj_c.o" "$work/hoist.il" && cmp -s "$work/obj_a.o" "$work/obj_c.o"; then
  echo "ok direct object emission (--obj / -c)"
else
  echo "FAIL direct object emission (--obj / -c)"; fail=1
fi

# for size (-z -f -B): a section for each function, functions aligned to 2 bytes and no endbr64; the same program, also from the
# code generator's own assembler, and a function that nothing calls leaves the link with --gc-sections
if "$cg" -z -f -B -o "$work/size.s" "$work/hoist.il" && ! grep -q 'endbr64\|^\.balign 16' "$work/size.s" &&
   [ "$(grep -c '^\.section \.text\.' "$work/size.s")" = "$(grep -c '^/\* end function' "$work/size.s")" ] &&
   "$cg" -o "$work/size0.s" "$work/hoist.il" && grep -q endbr64 "$work/size0.s" && ! grep -q '^\.section \.text\.' "$work/size0.s" &&
   cc -o "$work/size_run" "$work/hoist.c" "$work/size.s" && "$work/size_run" &&
   "$cg" -z -f -B -c -o "$work/size.o" "$work/hoist.il" && cc -o "$work/size_run2" "$work/hoist.c" "$work/size.o" && "$work/size_run2" &&
   printf 'export function w $size_unused() {\n@start\n\tret 7\n}\nexport function w $size_used() {\n@start\n\tret 0\n}\n' > "$work/gc.il" &&
   "$cg" -f -o "$work/gc.s" "$work/gc.il" && printf 'int size_used(void); int main(void) { return size_used(); }\n' > "$work/gc.c" &&
   cc -Wl,--gc-sections -o "$work/gc_run" "$work/gc.c" "$work/gc.s" && "$work/gc_run" && ! nm "$work/gc_run" | grep -q size_unused; then
  echo "ok options for size (-z -f -B)"
else
  echo "FAIL options for size (-z -f -B)"; fail=1
fi

# parallel codegen (-j N): byte-for-byte identical to -j 1 on a >64 KiB multi-function module with types, data, dbgfile, float constants and loops
ruby -e '
  puts "type :pair = { d, l }"
  puts "data $g0 = { l 42 }"
  400.times do |i|
    puts "dbgfile \"f#{i % 5}.c\"" if i % 40 == 0
    puts "export function d $f_#{i}(d %x, l %n) {\n@start\n  dbgloc #{i + 1}, 1\n  %c0 =w csgtl %n, 0\n  jnz %c0, @loop, @done"
    puts "@loop\n  %i =l phi @start 0, @loop %i1\n  %s =d phi @start d_#{i + 1}.5, @loop %s1"
    puts "  %s1 =d add %s, %x\n  %i1 =l add %i, 1\n  %c =w csltl %i1, %n\n  jnz %c, @loop, @done"
    puts "@done\n  %r =d phi @start d_0.25, @loop %s1\n  ret %r\n}"
  end
' > "$work/par.il"
if "$cg" -V -j 1 -o "$work/par1.s" "$work/par.il" && "$cg" -V -j 4 -o "$work/par4.s" "$work/par.il" && cmp -s "$work/par1.s" "$work/par4.s"; then
  echo "ok parallel codegen (-j 1 == -j 4)"
else
  echo "FAIL parallel codegen (-j 1 != -j 4)"; fail=1
fi

# values that change places, in slots near and far (swap.rb)
for n in 24 300; do
  ruby tests/pathb-cg/swap.rb $n > "$work/swap.il"
  for o in -n ""; do
    "$cg" $o -o "$work/swap.s" "$work/swap.il" && { [ -z "$o" ] || { ! grep -q xmm "$work/swap.s" && grep -q 'popq [-0-9]' "$work/swap.s"; }; } &&
      cc -no-pie -o "$work/swap" "$work/swap.s" && "$work/swap" && echo "ok $n $o" || echo "FAIL $n $o"
  done
done > "$work/swaps" 2>&1; result "values that change places" "$work/swaps"

# a branch on a value already tested, the overflow flag of a sum, functions whose calls are all tail calls (flags/): the forms that
# are taken, those that have to stay, and what both give
{
  d=tests/pathb-cg/flags
  for n in known overflow tails; do
    "$cg" -o "$work/$n.s" $d/$n.il && "$cg" -o "$work/$n-not.s" $d/$n-not.il && cc -no-pie -o "$work/$n" $d/$n.c "$work/$n.s" "$work/$n-not.s" &&
      "$work/$n" | sed "s/values/$n: values/" || echo "FAIL $n: build"
  done
  taken() { [ "$(grep -cE "$2" "$work/$1.s")" = "$3" ] && echo "ok $1 $2" || echo "FAIL $1: $2 is not there $3 times"; }
  taken known '	set' 0; taken known-not '	set' 2
  taken overflow '	jn?o ' 7; taken overflow-not '	jn?o ' 0; taken overflow '	(xor|and)q' 0
  taken tails 'rbp|call' 0; taken tails '	jmp (first|second|third)' 3; taken tails-not 'callq' 4; taken tails-not 'pushq %rbp' 4
  "$cg" -S -o "$work/tails.s" $d/tails.il && taken tails 'callq' 3
} > "$work/flags" 2>&1; result "branches decided before, overflow flags, tail calls only" "$work/flags"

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
  # who makes the code: this by default, or the one that NFCXX_QBE names (here one that says so, and is this)
  printf '#!/bin/sh\necho run >> "%s/qbe.log"\nexec "%s" "$@"\n' "$work" "$cg" > "$work/aqbe"; chmod +x "$work/aqbe"
  for c in "default::0" "another:$work/aqbe:1"; do
    IFS=: read -r name set other <<< "$c"
    rm -f "$work/qbe.log" "$work/w.s"
    NFCXX_QBE=$set NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error ./nfcc -O2 -S "$work/d.c" -o "$work/w.s" 2> "$work/w.err" || cat "$work/w.err"
    if grep -q '\.Lxbb' "$work/w.s" && [ "$([ -e "$work/qbe.log" ] && echo 1 || echo 0)" = "$other" ]; then echo "ok the choice: $name"; else echo "FAIL the choice: $name"; fail=1; fi
  done
  export NFCXX_PATHB_FALLBACK=error
  if ./nfcc -O2 -c "$work/d.c" -o "$work/d.o" 2> "$work/d.err" && ./nfcc -O2 -g -c "$work/d.c" -o "$work/dg.o" 2>> "$work/d.err" &&
     cc -o "$work/d" "$work/d.o" && [ "$("$work/d")" = 6789.5 ] && ./nfcc -O2 -S "$work/d.c" -o "$work/d.s" &&
     grep -q '\.Lxbb' "$work/d.s"; then   # (its own labels)
    for o in d dg; do objcopy -O binary -j .text "$work/$o.o" "$work/$o.text"; done
    if cmp "$work/d.text" "$work/dg.text" && readelf -S "$work/dg.o" | grep -q '\.debug_line'; then echo "ok the driver"
    else echo "FAIL the driver with -g"; fail=1; fi
  else echo "FAIL the driver"; tail -5 "$work/d.err"; fail=1; fi
  # --avx2
  echo 'void f(int *a, int *b, int n) { for (int i = 0; i < n; i++) a[i] += b[i]; }' > "$work/y.c"
  if ruby scripts/pathb-cc.rb --vectorize --avx2 "$work/y.c" -o "$work/y.o" 2> "$work/d.err" && objdump -d "$work/y.o" | grep -q 'vpaddd.*ymm'; then echo "ok the driver: --avx2"
  else echo "FAIL the driver: --avx2"; tail -5 "$work/d.err"; fail=1; fi
fi
exit $fail
