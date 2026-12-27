#!/usr/bin/env bash
# -fno-rtti -fno-exceptions: the unit has its own loops over arrays of objects (be/nfcxx_vec_rt.cpp) and no type information, so it
# links without the C++ runtime, as gcc's does; the result is that of g++.
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
result() { if [ $1 = 0 ]; then echo "ok   $2"; else echo "FAIL $2"; [ -s "$tmp/log" ] && head -20 "$tmp/log"; fail=1; fi; }
if [ "$(getconf LONG_BIT)" = 64 ]; then ruby "$root/scripts/gen-vec-rt.rb" --check; result $? "be/nfcxx_vec_rt.h is that of be/nfcxx_vec_rt.cpp"; fi
g++ -w -fno-rtti -fno-exceptions arrays.cpp -o "$tmp/g" && "$tmp/g" > "$tmp/want" || exit 1
for o in -O0 -O2; do
  "$root/nfcxx" -w $o -fno-rtti -fno-exceptions -c arrays.cpp -o "$tmp/t.o" 2> "$tmp/log"; result $? "$o: compiles"
  nm -u "$tmp/t.o" | grep '__cxa_\|_ZT\|_Zna\|__gxx' > "$tmp/log"; [ $? = 1 ]; result $? "$o: nothing of the C++ runtime"
  "$root/nfcxx" "$tmp/t.o" -o "$tmp/t" 2> "$tmp/log" && "$tmp/t" > "$tmp/got" && diff "$tmp/want" "$tmp/got" > "$tmp/log"; result $? "$o: runs"
done
"$root/nfcxx" -w arrays.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t" > "$tmp/got" && diff "$tmp/want" "$tmp/got" > "$tmp/log"; result $? "with exceptions"
exit $fail
