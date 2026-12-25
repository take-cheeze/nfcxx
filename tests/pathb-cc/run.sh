#!/bin/bash
# scripts/pathb-cc.rb (the Ruby port) must produce the objects scripts/pathb-cc (bash, tests/pathb-cc/oracle.sh: the committed script of this branch, which runs scripts/pathb-dump.rb) produces: for
# each case, the same exit status, and for an object the same symbols (nm) and disassembly (objdump). The oracle's sandbox has
# the repository's scripts (its front end is scripts/pathb-dump.rb, both versions run the same one) and the built QBE and harness.
#   bash tests/pathb-cc/run.sh
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
sb=$work/sb; mkdir -p "$sb/scripts"
for f in "$repo"/scripts/*; do ln -s "$f" "$sb/scripts/"; done
rm -f "$sb/scripts/pathb-cc.rb"; cp "$repo/tests/pathb-cc/oracle.sh" "$sb/scripts/pathb-cc"; chmod +x "$sb/scripts/pathb-cc"
rm -f "$sb/scripts/host-sys.sh"; cp "$repo/tests/host-sys/oracle.sh" "$sb/scripts/host-sys.sh"   # the bash original (the oracle sources it)
ln -s "$repo/build" "$sb/build"; ln -s "$repo/tools" "$sb/tools"; ln -s "$repo/lib" "$sb/lib"
cd "$work" || exit 1
printf 'int f(int x) { return x * 3 + 1; }\n' > plain.cc
printf 'template <class T> T id(T x) { return x; }\nint g(int *p, int n) { int s = 0; for (int i = 0; i < n; i++) s += id(p[i]); return s; }\n' > tmpl.cc
printf 'struct S { int a; long b; };\nint h(S s) { int v[4] = {1, 2, 3, 4}; return s.a + v[s.a & 3]; }\n' > agg.cc
printf 'int uc(void) { char c = 200; return c; }\n' > uchar.cc
printf 'int bad( {\n' > broken.cc

# The port vectorizes loops by default on x86-64 Linux; the oracle is older than that default, so there it gets the flag. The
# no-vectorize case drops the port's --no-vectorize, which the oracle does not know, and leaves the oracle at its own default.
oracle_default=(); [ "$(uname -sm)" != "Linux x86_64" ] || oracle_default=(--vectorize)

# one case: NAME, the environment (VAR=value ... or none) and the arguments
cases=(
  "plain:|-c plain.cc -o out.o"
  "template:|-c tmpl.cc -o out.o"
  "aggregate:|-c agg.cc -o out.o"
  "vectorize:|--vectorize -c tmpl.cc -o out.o"
  "no-vectorize:|--no-vectorize -c tmpl.cc -o out.o"
  "no-ir-opt:|--ir-opt=none -c tmpl.cc -o out.o"
  "ir-opt-inline-explicit:|--ir-opt=inline -c tmpl.cc -o out.o"
  "asan:|--asan -c plain.cc -o out.o"
  "safe-pointers:|--safe-pointers -c plain.cc -o out.o"
  "unsigned-char:|-funsigned-char -c uchar.cc -o out.o"
  "timeout-zero:|--timeout=0 -c plain.cc -o out.o"
  "pic:|--pic -c plain.cc -o out.o"
  "no-fp-trap:|--no-fp -c plain.cc -o out.o"
  "default-out-name:|-c plain.cc"
  "std-and-defs:|-std=c++17 -DX=2 -c plain.cc -o out.o"
  "bad-source:|-c broken.cc -o out.o"
  "no-input:|-c -o out.o"
)
pass=0; fail=0
for c in "${cases[@]}"; do
  name=${c%%:*}; rest=${c#*:}; envs=${rest%%|*}; args=${rest#*|}
  for side in bash ruby; do
    d=$work/$name-$side; mkdir -p "$d"; cp plain.cc tmpl.cc agg.cc uchar.cc broken.cc "$d/"
    if [ "$side" = bash ]; then prog="$sb/scripts/pathb-cc"; else prog="$repo/scripts/pathb-cc.rb"; fi
    if [ "$side" = bash ]; then runner=bash; else runner=ruby; fi
    side_args=$args
    if [ "$side" = bash ]; then
      case " $args " in *" --no-vectorize "*) side_args=${args/--no-vectorize /} ;; *) side_args="${oracle_default[*]} $args" ;; esac
    fi
    (cd "$d" && env -i PATH="$PATH" HOME="$HOME" $envs $runner "$prog" $side_args > "$d.out" 2> "$d.err"); eval "st_$side=\$?"
  done
  if [ "$st_bash" != "$st_ruby" ]; then fail=$((fail + 1)); echo "FAIL $name: status bash=$st_bash ruby=$st_ruby"; continue; fi
  case $name in bad-source|no-input) want_fail=1 ;; *) want_fail=0 ;; esac   # any other case that fails on both sides compares nothing
  if [ $((st_bash != 0)) != $want_fail ]; then fail=$((fail + 1)); echo "FAIL $name: status $st_bash on both sides: $(tail -3 "$work/$name-ruby.err")"; continue; fi
  if [ "$st_bash" != 0 ]; then pass=$((pass + 1)); echo "pass $name (both fail with status $st_bash)"; continue; fi
  objs_b=$(cd "$work/$name-bash" && ls *.o 2>/dev/null | tr '\n' ' '); objs_r=$(cd "$work/$name-ruby" && ls *.o 2>/dev/null | tr '\n' ' ')
  if [ "$objs_b" != "$objs_r" ]; then fail=$((fail + 1)); echo "FAIL $name: objects bash [$objs_b] ruby [$objs_r]"; continue; fi
  same=1
  for o in $objs_b; do
    if [ "$(nm -a "$work/$name-bash/$o")" != "$(nm -a "$work/$name-ruby/$o")" ] || \
       [ "$(objdump -dr "$work/$name-bash/$o" | tail -n +4)" != "$(objdump -dr "$work/$name-ruby/$o" | tail -n +4)" ]; then
      same=0; echo "FAIL $name: $o differs"
    fi
  done
  if [ $same = 1 ]; then pass=$((pass + 1)); echo "pass $name ($objs_b)"; else fail=$((fail + 1)); fi
done
# the two vectorize cases must not compare the same code
if [ ${#oracle_default[@]} != 0 ]; then
  if cmp -s "$work/vectorize-ruby/out.o" "$work/no-vectorize-ruby/out.o"; then
    fail=$((fail + 1)); echo "FAIL --no-vectorize: the same object as --vectorize"
  elif ! cmp -s "$work/vectorize-ruby/out.o" "$work/template-ruby/out.o"; then
    fail=$((fail + 1)); echo "FAIL default: not the object of --vectorize"
  else pass=$((pass + 1)); echo "pass --vectorize is the default, and --no-vectorize turns it off"; fi
fi
# the checks of a function that fail the same way share one call of the trap helper, with -g too
# (--no-null-faults: the checks stay, though the stores behind them would fault)
printf '%s\n' 'struct P { int a, b; };' 'int f(P* p, P* q, P* r) { p->a = 1; q->b = 2; r->a = 3; return 0; }' > "$work/shared.cpp"
for flag in "" " -g"; do
  want=1; mkdir -p "$work/keep${flag# }"
  # shellcheck disable=SC2086
  "${RUBY:-ruby}" "$repo/scripts/pathb-cc.rb" $flag --no-null-faults --keep="$work/keep${flag# }" "$work/shared.cpp" -o "$work/shared.o" >/dev/null 2>&1
  got=$(grep -cE '^[[:space:]](callq?|bl)[[:space:]]+_?pathb_check' "$work/keep${flag# }/shared.s")
  if [ "$got" = "$want" ]; then pass=$((pass + 1)); echo "pass shared checks$flag"; else fail=$((fail + 1)); echo "FAIL shared checks$flag: $got calls, not $want"; fi
done
# without --no-null-faults the stores of f fault by themselves on x86-64 Linux, and no check is left
if [ "$(uname -s)-$(uname -m)" = Linux-x86_64 ]; then
  mkdir -p "$work/keepn"
  "${RUBY:-ruby}" "$repo/scripts/pathb-cc.rb" --keep="$work/keepn" "$work/shared.cpp" -o "$work/shared.o" >/dev/null 2>&1
  if [ -s "$work/keepn/shared.s" ] && ! grep -qE '^[[:space:]]callq?[[:space:]]+pathb_check' "$work/keepn/shared.s"; then pass=$((pass + 1)); echo "pass null checks left to the processor"
  else fail=$((fail + 1)); echo "FAIL null checks left to the processor: a check is left, or no assembly"; fi
fi
# `break` out of a range-based for runs the destructors of the range and the iterators (scripts/setup-pathb.sh patches EDG's lowering; the
# front end of --backend=gcc is not patched, so this is no case of tests/cases)
if "$repo/nfcxx" --backend=pathb "$repo/tests/pathb-cc/range_for_break_dtor.cpp" -o "$work/rfb" >/dev/null 2>&1 && "$work/rfb"; then
  pass=$((pass + 1)); echo "pass break out of a range-based for"
else fail=$((fail + 1)); echo "FAIL break out of a range-based for: a destructor is skipped, or it did not build"; fi
echo "passed $pass, failed $fail"
[ "$fail" = 0 ]
