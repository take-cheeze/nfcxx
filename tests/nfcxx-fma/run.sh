#!/bin/sh
# -mfma -ffp-contract=fast contracts a product and a sum into one vfmadd213 on Path B; without the contract
# (or with it turned off again) the code stays mulsd/addsd. The driver must forward -ffp-contract= to
# pathb-cc (it used to drop it, so the contraction never fired on real C++). Skips without the front ends.
set -u
cd "$(dirname "$0")/../.."
[ -x build/pathb/cmake/bin/cpfe ] && [ -x build/edg/bin/cpfe ] || { echo "skip: the front ends are not built"; exit 0; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
pass=0; fail=0
check() { if [ "$2" = 0 ]; then pass=$((pass+1)); echo "ok   $1"; else fail=$((fail+1)); echo "FAIL $1"; fi }
cat > "$work/dot.cc" <<'EOF'
double dot(const double* a, const double* b, const double* c, int n) {
  double s = 0;
  for (int i = 0; i < n; i++) s += a[i] * b[i] + c[i];
  return s;
}
EOF
ruby scripts/nfcxx.rb -O2 -mfma -ffp-contract=fast -c "$work/dot.cc" -o "$work/dot.o" 2>/dev/null; check "compile with -mfma -ffp-contract=fast" $?
objdump -d "$work/dot.o" | grep -q vfmadd213sd; check "contracts to vfmadd213sd" $?
ruby scripts/nfcxx.rb -O2 -mfma -c "$work/dot.cc" -o "$work/dot2.o" 2>/dev/null; check "compile with -mfma only" $?
[ "$(objdump -d "$work/dot2.o" | grep -c vfmadd213)" = 0 ]; check "no contraction without -ffp-contract=fast" $?
ruby scripts/nfcxx.rb -O2 -mfma -ffast-math -ffp-contract=off -c "$work/dot.cc" -o "$work/dot3.o" 2>/dev/null; check "compile with -ffp-contract=off last" $?
[ "$(objdump -d "$work/dot3.o" | grep -c vfmadd213)" = 0 ]; check "-ffp-contract=off after -ffast-math wins" $?
ruby scripts/nfcxx.rb -O2 -mfma -ffast-math -c "$work/dot.cc" -o "$work/dot4.o" 2>/dev/null; check "compile with -ffast-math" $?
objdump -d "$work/dot4.o" | grep -q vfmadd213sd; check "-ffast-math implies contraction" $?
echo "nfcxx-fma: $pass passed, $fail failed"
[ "$fail" = 0 ]
