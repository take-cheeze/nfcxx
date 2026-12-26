// PATHB-ONLY: a member alias template whose name for an outer template is declared again later in the class
// EXPECT: 0
// Eric Niebler's meta (range-v3): `invoke` in F is the one outside the class, as where F is declared, and stays that when F is
// scanned again for an instance of the class, which has an invoke of its own.
struct quote { template <class A, class B> using invoke = A; };
template <class Fn, class... T> using invoke = typename Fn::template invoke<T...>;
template <class Fn, class T0> struct compose {
  template <class X, class Y> using F = invoke<Fn, X, Y>;
  template <class S> using invoke = F<F<S, T0>, T0>;
};
template <class A, class B> struct same { static constexpr int v = 0; };
template <class A> struct same<A, A> { static constexpr int v = 1; };

template <class T> int fn(T) { return 1; }
struct outer {
  template <class T> struct first { static constexpr int v = 5; };
  template <class T0> struct in {
    template <class X> using R = decltype(fn(X()));   // ::fn
    template <class X> using G = first<X>;            // outer::first
    static char *fn(T0);
    template <class X> struct first { static constexpr int v = 6; };
    template <class X> using H = first<X>;            // in::first
    static char *use(T0 t) { return fn(t); }          // a body sees all members
    static constexpr int late() { return sizeof(after); }
    using after_t = char[3];
    static after_t after;
  };
};

int main() {
  if (!same<invoke<compose<quote, long>, int>, int>::v) return 1;
  if (!same<outer::in<int>::R<int>, int>::v) return 2;
  if (outer::in<int>::G<int>::v != 5 || outer::in<int>::H<int>::v != 6) return 3;
  if (!same<decltype(outer::in<int>::use(1)), char *>::v || outer::in<int>::late() != 3) return 4;
  return 0;
}
