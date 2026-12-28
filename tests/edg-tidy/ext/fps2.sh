# False positives that only edg-tidy reported (expected values: clang-tidy 23).
MN=readability-magic-numbers
mkdir -p "$TMP/fps2"
echo '#define HDR(c) use(c)' > "$TMP/fps2/h.h"
cat > "$TMP/fps2/magic.cpp" <<'EOT'
#include "h.h"
#define CHECK(c) do { if (!(c)) use(1); } while (0)
#define N 42
int use(int);
struct V { int *begin(); int *end(); V(double, int); };
void f(int *p) {
  CHECK(use(46) == 0);
  CHECK(use(0) == 9.5);
  HDR(47);
  use(N);
  for (int x : V(52.5, 57)) use(x + 51);
  for (int i = 55; i < 56; ++i) {}
}
struct Bits { unsigned lo : 3, hi : 5; };
const double lows[] = {7.0}, highs[] = {8.0};
EOT
FPS2="$($BIN --checks="-*,$MN" "$TMP/fps2/magic.cpp" -- -std=c++17 2>&1)"
for want in 8:19:9.5 11:37:51 12:16:55 12:24:56; do
  assert_contains "magic $want" "$FPS2" "magic.cpp:${want%:*}: warning: ${want##*:} is a magic number"
done
assert_eq "magic count" "$(grep -c 'is a magic number' <<<"$FPS2")" 4
