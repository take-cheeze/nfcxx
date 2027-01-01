// EXPECT: 0
// memcpy of a constant number of bytes, which Path B writes as loads and stores up to 16 bytes, and up to 64 on x86-64
// (scripts/pathb-ssa-qbe.rb, small_memcpy): every size from 1 to 70, the bytes around the destination, the result,
// a source that was just stored in parts (a structure of 17 bytes that is assigned), and a copy whose source is its
// destination's neighbour.
#include <string.h>

static unsigned char src[96], dst[96];
static int fails;

template <unsigned N> __attribute__((noinline)) static void *copy(unsigned char *d, const unsigned char *s) {
  return memcpy(d, s, N);
}
template <unsigned N> static void one() {
  for (unsigned at = 0; at < 3; at++) {
    memset(dst, 0xee, sizeof dst);
    void *r = copy<N>(dst + 8 + at, src + at * 5);
    if (r != dst + 8 + at) fails |= 1;
    for (unsigned k = 0; k < sizeof dst; k++) {
      const unsigned char want = k >= 8 + at && k < 8 + at + N ? src[at * 5 + k - 8 - at] : 0xee;
      if (dst[k] != want) fails |= 2;
    }
  }
}
template <unsigned N> static void upto() {
  one<N>();
  if (N > 1) upto<N - 1>();
}
template <> void upto<0>() {}

struct View { const char *p; unsigned long n; };
struct Capture { View v; bool ok; };          // 17 bytes of 24
struct Result { bool ok; Capture caps[3]; };  // 80 bytes
__attribute__((noinline)) static Result fill(const char *text, const unsigned long *slots) {
  Result res{};
  res.ok = true;
  for (unsigned i = 0; i < 3; i++)
    if (slots[2 * i] <= slots[2 * i + 1]) res.caps[i] = Capture{View{text + slots[2 * i], slots[2 * i + 1] - slots[2 * i]}, true};
  return res;
}
struct Block { unsigned long long w[5]; unsigned char tail[3]; };   // 43 bytes of 48
__attribute__((noinline)) static void shift(Block *b) {
  memcpy(b, b + 1, sizeof(Block));
  memcpy(b + 1, b + 2, 43);
}

int main() {
  for (unsigned k = 0; k < sizeof src; k++) src[k] = (unsigned char)(k * 37 + 11);
  upto<70>();

  const char *text = "the quick brown fox";
  const unsigned long slots[6] = {4, 9, 12, 10, 16, 19};
  const Result r = fill(text, slots);
  if (!r.ok || !r.caps[0].ok || r.caps[0].v.p != text + 4 || r.caps[0].v.n != 5) fails |= 4;
  if (r.caps[1].ok || r.caps[1].v.p || r.caps[1].v.n) fails |= 4;
  if (!r.caps[2].ok || r.caps[2].v.p != text + 16 || r.caps[2].v.n != 3) fails |= 4;

  Block b[3];
  for (unsigned i = 0; i < 3; i++) {
    for (unsigned k = 0; k < 5; k++) b[i].w[k] = 1000 * i + k;
    for (unsigned k = 0; k < 3; k++) b[i].tail[k] = (unsigned char)(10 * i + k);
  }
  shift(b);
  for (unsigned i = 0; i < 2; i++) {
    for (unsigned k = 0; k < 5; k++)
      if (b[i].w[k] != 1000 * (i + 1) + k) fails |= 8;
    for (unsigned k = 0; k < 3; k++)
      if (b[i].tail[k] != 10 * (i + 1) + k) fails |= 8;
  }
  return fails;
}
