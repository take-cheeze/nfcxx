// GCC 14's and clang's __builtin_addc / __builtin_subc family ({fmt} uses __builtin_addcll), compared with the same arithmetic written
// out.
// NFCXX-FLAGS: --gnu-version=140000
// GCC-SKIP: the built-ins are GCC 14's
// EXPECT: 42
#if !__has_builtin(__builtin_addcll) || !__has_builtin(__builtin_subcll)
#error GCC 14 has these
#endif
template <class T> struct R { T value, carry; bool operator==(const R &) const = default; };
template <class T> R<T> add(T a, T b, T c) { T s = a + b, t = s + c; return {t, T(s < a || t < s)}; }
template <class T> R<T> sub(T a, T b, T c) { T s = a - b, t = s - c; return {t, T(a < b || s < c)}; }

template <class T, class Add, class Sub> bool test(Add f, Sub g) {
  T v[] = {0, 1, 2, T(-1), T(-2), T(1) << (sizeof(T) * 8 - 1)};
  for (volatile T a : v)
    for (volatile T b : v)
      for (volatile T c : v) {
        R<T> r, q;
        r.value = f(a, b, c, &r.carry);
        q.value = g(a, b, c, &q.carry);
        if (!(r == add<T>(a, b, c)) || !(q == sub<T>(a, b, c))) return false;
      }
  return true;
}

int main() {
  if (!test<unsigned>([](unsigned a, unsigned b, unsigned c, unsigned *o) { return __builtin_addc(a, b, c, o); },
                      [](unsigned a, unsigned b, unsigned c, unsigned *o) { return __builtin_subc(a, b, c, o); })) return 1;
  using L = unsigned long;
  if (!test<L>([](L a, L b, L c, L *o) { return __builtin_addcl(a, b, c, o); }, [](L a, L b, L c, L *o) { return __builtin_subcl(a, b, c, o); }))
    return 2;
  using LL = unsigned long long;
  if (!test<LL>([](LL a, LL b, LL c, LL *o) { return __builtin_addcll(a, b, c, o); },
                [](LL a, LL b, LL c, LL *o) { return __builtin_subcll(a, b, c, o); })) return 3;
  return 42;
}
