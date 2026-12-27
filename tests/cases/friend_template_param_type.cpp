// EXPECT: 0
// PATHB-ONLY: a friend template's default argument whose type names an earlier non-type parameter
// A friend function template of a class template: the type of a template parameter depends on another one, a non-type one.
// (range-v3's test iterators; the call found no match.)
template <bool B, class T = void> struct enable {};
template <class T> struct enable<true, T> { using type = T; };
template <bool B, class T> using if_c = typename enable<B, T>::type;

template <class It, bool Sized> struct In {
  It it;
  explicit In(It i) : it(i) {}
  template <bool S> In(const In<It, S> &u) : it(u.it) {}
  template <bool B = Sized, if_c<B, int> = 42>
  friend long operator-(const In &x, const In &y) { return x.it - y.it; }
  template <class Q, bool B = Sized, typename enable<B, Q>::type V = 7>
  friend int second(const In &, Q q) { return q + V; }
  template <int N = 3, typename enable<(N > 2), int>::type A = 1, char (*P)[N] = nullptr>
  friend int third(const In &) { return N + A + sizeof(*P); }
  template <bool B, typename enable<B, int>::type = 0> friend int pick(const In &) { return 1; }
  template <bool B, typename enable<!B, int>::type = 0> friend int pick(const In &) { return 2; }
};
template <bool B, typename enable<B, int>::type = 0> int pick();   // so that pick<true>(x) is a template before C++20

template <class S, class I, class = void> struct sized { static constexpr bool value = false; };
template <class S, class I> struct sized<S, I, decltype(void(*(const S *)0 - *(const I *)0))> { static constexpr bool value = true; };
static_assert(sized<In<int *, true>, In<int *, true>>::value);
static_assert(sized<In<int *, true>, In<int *, false>>::value);
static_assert(!sized<In<int *, false>, In<int *, false>>::value);

// the friend is a member template of another class template: two lists of parameters
template <int S> struct Out;
template <int K> struct Holder {
  template <int N, typename enable<(N > K), int>::type V> static int get(const Out<K> &o) { return o.v + N + V; }
};
template <int S> struct Out {
  int v = S;
  template <int K> template <int N, typename enable<(N > K), int>::type V> friend int Holder<K>::get(const Out<K> &);
};

int main() {
  int a[8];
  In<int *, false> x(a);
  In<int *, true> y(a + 5);
  if (y - x != 5 || y - y != 0) return 1;
  if (second(y, 3) != 10) return 2;
  if (third(x) != 7) return 3;
  if (pick<true>(x) != 1 || pick<false>(y) != 2) return 4;
  return 0;
}
