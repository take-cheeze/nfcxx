#!/usr/bin/env bash
# Stores side by side and masks of packed bytes, straight from IL, with the vectorizers of tools/pathb-cg on: borrows between the lanes, odd
# numbers of stores, an address that is not aligned, a hole.
set -euo pipefail
[[ $(uname -s)-$(uname -m) == Linux-x86_64 ]] || exit 0
cd "$(dirname "$0")/../.."
cg=${NFCXX_QBE:-$(ruby scripts/pathb-cg.rb)}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ruby > "$tmp/packed.ssa" <<'RB'
[8, 16, 32].each do |width|
  ones = ((1 << 64) - 1) / ((1 << width) - 1)
  puts <<~IL
    export function l $mask#{width}(l %x) {
    @start
      %sub =l sub %x, #{ones}
      %inv =l xor %x, -1
      %a =l and %inv, %sub
      %m =l and %a, #{ones << (width-1)}
      ret %m
    }
  IL
end
# Odd length, decreasing values, and an unaligned starting address.
puts 'export function $fill(l %base, l %x) {', '@start'
(1..13).each do |i|
  puts " %v#{i} =l add %x, #{100-3*i}", " %p#{i} =l add %base, #{8*i}", " storel %v#{i}, %p#{i}"
end
puts ' ret', '}'
# Neither side of the hole is long enough to form a pack.
puts 'export function $gap(l %base, l %x) {', '@start'
(1..10).each do |i|
  offset = i > 5 ? i+1 : i
  puts " %v#{i} =l add %x, #{i}", " %p#{i} =l add %base, #{8*offset}", " storel %v#{i}, %p#{i}"
end
puts ' ret', '}'
# Keep a subtraction that also feeds another result.
puts <<~IL
  export function l $shared(l %x) {
  @start
    %s =l sub %x, 72340172838076673
    %i =l xor %x, -1
    %a =l and %s, %i
    %m =l and %a, -9187201950435737472
    %r =l xor %m, %s
    ret %r
  }
IL
RB
"$cg" -V "$tmp/packed.ssa" > "$tmp/packed.s"
cc -O2 "$tmp/packed.s" -x c -o "$tmp/test" - <<'C'
#include <stdint.h>
#include <string.h>
extern uint64_t mask8(uint64_t), mask16(uint64_t), mask32(uint64_t);
extern uint64_t shared(uint64_t);
extern void fill(void *, uint64_t), gap(void *, uint64_t);
int main(void) {
    uint64_t x = 0;
    unsigned char data[114];
    memset(data, 0x55, sizeof data);
    for (int i = 0; i < 100000; i++) {
        // Include entire chains of borrows and all possible low two bytes.
        if (i < 65536) x = i;
        else x = x * UINT64_C(6364136223846793005) + 1;
        #define CHECK(w) do { \
            uint64_t ones = UINT64_MAX / ((UINT64_C(1) << w) - 1); \
            if (mask##w(x) != ((x - ones) & ~x & (ones << (w-1)))) return w; \
        } while (0)
        CHECK(8);
        CHECK(16);
        CHECK(32);
        uint64_t sub = x - UINT64_C(72340172838076673);
        if (shared(x) != ((sub & ~x & UINT64_C(0x8080808080808080)) ^ sub)) return 3;
        memset(data, 0x55, sizeof data);
        gap(data+1, x);
        for (int j = 1; j <= 11; j++) {
            uint64_t v, want = j == 6 ? UINT64_C(0x5555555555555555) : x + (j > 5 ? j-1 : j);
            memcpy(&v, data+1+8*j, sizeof v);
            if (v != want) return 4;
        }
        fill(data+1, x);
        if (data[8] != 0x55 || data[113] != 0x55) return 1;
        for (int j = 1; j <= 13; j++) {
            uint64_t v;
            memcpy(&v, data+1+8*j, sizeof v);
            if (v != x+100-3*j) return 2;
        }
    }
}
C
"$tmp/test"
echo 'ok   packed masks and consecutive integer stores'
