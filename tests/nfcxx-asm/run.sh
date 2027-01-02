#!/bin/sh
# -S emits assembly on Path B: the unit goes through pathb-cc --asm (no assembler, no object), named .s by
# default or -o FILE. It used to fall through to the link and produce nothing. Skips without the front ends.
set -u
cd "$(dirname "$0")/../.."
[ -x build/pathb/cmake/bin/cpfe ] && [ -x build/edg/bin/cpfe ] || { echo "skip: the front ends are not built"; exit 0; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass+1)); echo "ok   $1"; else fail=$((fail+1)); echo "FAIL $1"; fi }
cat > "$work/dot.cc" <<'EOF'
double dot(const double* a, const double* b, int n) {
  double s = 0;
  for (int i = 0; i < n; i++) s += a[i] * b[i];
  return s;
}
EOF
cat > "$work/f.c" <<'EOF'
int f(int x) { return x * 3 + 1; }
EOF
ruby scripts/nfcxx.rb -O2 -S "$work/dot.cc" -o "$work/dot.s" 2>/dev/null; check "C++ -S -o compiles" $?
[ -f "$work/dot.s" ] && head -1 "$work/dot.s" | grep -q '^\.text'; check "C++ -S writes assembly" $?
grep -q 'mulsd' "$work/dot.s"; check "C++ -S has the loop" $?
( cd "$work" && ruby "$OLDPWD/scripts/nfcxx.rb" -O2 -S dot.cc 2>/dev/null ); check "C++ -S without -o compiles" $?
[ -f "$work/dot.s" ]; check "C++ -S without -o names it .s" $?
ruby scripts/nfcxx.rb -O2 -S "$work/f.c" -o "$work/f.s" 2>/dev/null; check "C -S -o compiles" $?
grep -q '^\.globl f' "$work/f.s"; check "C -S writes assembly" $?
ruby scripts/nfcxx.rb -O2 -c "$work/dot.cc" -o "$work/dot.o" 2>/dev/null; check "-c still compiles" $?
file "$work/dot.o" | grep -q 'relocatable'; check "-c still writes an object" $?
echo "nfcxx-asm: $pass passed, $fail failed"
[ "$fail" = 0 ]
