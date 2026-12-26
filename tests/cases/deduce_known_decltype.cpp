// PATHB-ONLY: an argument of a type decltype(e) that is known while e still has a template parameter in it
// EXPECT: 0
// range-v3: f<F>(p) substitutes I = F first. it<decltype(I{b})> casts to decltype(F{b}), which is F whatever b is, and T of
// size_ok is deduced from it: F, not a type that is still dependent (enable_if's condition was not true then).
template<class T> T &&dv();
template<bool B> struct en {};
template<> struct en<true> { using type = int; };
struct F { int *p; F() = default; explicit F(int *q) : p(q) {} };
template<class I> I make(I);

template<class T, typename en<(sizeof(T) >= sizeof(void *))>::type = 0> long size_ok(T &&);
template<class T, class = typename en<__is_class(T)>::type> char is_cls(T *);
template<class R> using it = decltype(size_ok(static_cast<R &(*)()>(nullptr)()));
template<class R> using cv = decltype(size_ok((const volatile R &)dv<R>()));
template<class R> using pt = decltype(is_cls(static_cast<R *>(nullptr)));

template<class I, class B> auto f(B b) -> it<decltype(make(I{b}))> { return *I{b}.p; }
template<class I, class B> auto g(B b) -> cv<decltype(I{b})> { return *I{b}.p + 1; }
template<class I, class B> auto h(B b) -> pt<decltype(I(b))> { return char(*I{b}.p + 2); }
// one that must stay a failure
template<class I, class B> auto k(B b) -> it<decltype(I(b))> { return 1; }
template<class I> int k(...) { return 2; }

int main() {
  int a = 40;
  if (f<F>(&a) != 40 || g<F>(&a) != 41 || h<F>(&a) != 42) return 1;
  if (k<char>(5) != 2 || k<long>(5) != 1) return 2;
  return 0;
}
