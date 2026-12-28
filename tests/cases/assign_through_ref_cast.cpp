// A class assigned through a reference cast from a scalar, and read back through one (OpenFOAM's compressedSend).
// EXPECT: 0
struct V { double v[3]; };
struct W {
  double v[3];
  W() = default;
  W(const W &o) { for (int i = 0; i < 3; i++) v[i] = o.v[i]; }
  W &operator=(const W &o) { for (int i = 0; i < 3; i++) v[i] = o.v[i]; return *this; }
};
template <class T> __attribute__((noinline)) void put(float *a, const T *s, int n) {
  reinterpret_cast<T &>(a[n]) = s[0];
  reinterpret_cast<T &>(*(a + n + 6)) = s[1];
}
template <class T> __attribute__((noinline)) T take(const float *a, int n) { return reinterpret_cast<const T &>(a[n]); }
int main() {
  alignas(8) float a[20] = {}, b[20] = {};
  const V v[2] = {{{1, 2, 3}}, {{4, 5, 6}}};
  put(a, v, 2);
  W w[2];
  for (int i = 0; i < 3; i++) w[0].v[i] = 7 + i, w[1].v[i] = 10 + i;
  put(b, w, 2);
  const V p = take<V>(a, 2), q = take<V>(a, 8);
  const W r = take<W>(b, 2), t = take<W>(b, 8);
  __builtin_printf("%g %g %g %g %g %g / %g %g %g %g %g %g\n", p.v[0], p.v[1], p.v[2], q.v[0], q.v[1], q.v[2], r.v[0], r.v[1], r.v[2], t.v[0],
                   t.v[1], t.v[2]);
  V x;
  x = reinterpret_cast<V &>(*(a + 2));
  __builtin_printf("%g %g %g\n", x.v[0], x.v[1], x.v[2]);
  return 0;
}
