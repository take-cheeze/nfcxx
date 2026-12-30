// EXPECT: 0
// MACOS-XFAIL-gcc: macOS arm64 gcc backend: EDG's C generator writes a vector's ?: (line 27) only when gcc compiles its output, and fails an assertion with clang (c_gen_be.c, dump_expr); Path B passes here.
// GNU vector types (vector_size): arithmetic with a scalar broadcast, comparisons, ?:, subscripts (read and write),
// compound assignment through a struct member, by-value parameters and results, bit casts between
// element types. Path B keeps a vector as a memory object and calls a helper compiled by the host's GNU C++ for each
// operation (docs/notes/pathb-vectors.md). A cast between element types keeps the bits of the whole vector, also when the
// front end folds it: EDG converted (v2di)(v16qu){10, 1} element by element in a declaration's initializer.
// The exit code is the number of wrong answers.
typedef int v4si __attribute__((vector_size(16)));
typedef float v4sf __attribute__((vector_size(16)));
typedef unsigned char v16qu __attribute__((vector_size(16)));
typedef long long v2di __attribute__((vector_size(16)));
static const v4si kc = {1, -2, 3, -4};
constexpr v2di kbits = (v2di)(v16qu){10, 1, 0, 0, 0, 0, 0, 0, 2};
static_assert(kbits[0] == 266 && kbits[1] == 2, "a vector cast keeps the bits");
struct S { int tag; v4si v; };
__attribute__((noinline)) v4si twice(v4si a) { return a + a; }
__attribute__((noinline)) v2di widen(v16qu b) { return (v2di)b; }
static int bad;
#define CHECK(c) do { if (!(c)) ++bad; } while (0)
int main() {
  v4si a = {1, 2, 3, 4}, b = {10, 20, 30, 40};
  v4si c = a + b * 2 - (b >> 1);
  CHECK(c[0] == 16 && c[3] == 64);
  v4si m = a > (v4si){2, 2, 2, 2};
  CHECK(m[0] == 0 && m[2] == -1);
  v4si q = m ? a : b;
  CHECK(q[0] == 10 && q[3] == 4);
  v4si f = a * 3;
  CHECK(f[1] == 6);
  a[2] = 99; CHECK(a[2] == 99);
  a += kc; CHECK(a[0] == 2 && a[1] == 0);
  a = ~a; CHECK(a[0] == -3);
  v4sf fl = (v4sf){1.5f, 2.5f, -1.0f, 0.0f} * 2.0f;
  CHECK(fl[0] == 3.0f && fl[2] == -2.0f);
  v4si bits = (v4si)fl; CHECK(bits[0] == 0x40400000);
  v4si t = twice(kc); CHECK(t[1] == -4);
  struct S s = {7, kc}; s.v *= 2; CHECK(s.v[3] == -8 && s.tag == 7);
  v2di w = (v2di)(v16qu){10, 1}; CHECK(w[0] == 266 && w[1] == 0);
  v2di w2 = widen((v16qu){0, 0, 0, 0, 0, 0, 0, 0, 3}); CHECK(w2[0] == 0 && w2[1] == 3);
  CHECK(kbits[0] == 266 && kbits[1] == 2);
  return bad;
}
