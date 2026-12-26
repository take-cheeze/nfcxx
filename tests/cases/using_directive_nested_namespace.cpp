// PATHB-ONLY: using-directives of a block around a generic lambda, for a namespace in the one that is named
// EXPECT: 0
// range-v3: `next` is a member of an unnamed namespace in ranges, visible through `using namespace ranges;` in main. The lambda
// is instantiated from templates of ranges, where that unnamed namespace is visible at another scope; the lookup did not find it.
namespace r {
struct next_ { template <class T> constexpr T operator()(T p) const { return p + 1; } };
template <class T> struct constant { static constexpr T value{}; };
template <class T> constexpr T constant<T>::value;
namespace { constexpr auto &next = constant<next_>::value; }
inline namespace v1 { struct prev_ { template <class T> constexpr T operator()(T p) const { return p - 1; } }; constexpr prev_ prev{}; }
template <class T> T &&dv();
struct invoke_ { template <class F, class A> constexpr auto operator()(F &&f, A a) const -> decltype(f(a)) { return f(a); } };
constexpr invoke_ invoke{};
template <class F, class A> using result = decltype(invoke(dv<F>(), dv<A>()));
template <class F, class = result<F &, const char *>> const char *call(F f, const char *s) { return invoke(f, s); }
}
template <class F, class = r::result<F &, const char *>> const char *other(F f, const char *s) { return f(s); }

int main() {
  const char *s = "abc" + 1;
  {
    using namespace r;
    auto up = [](auto p) { return next(p); };
    auto down = [](auto p) { return prev(p); };
    if (*other(up, s) != 'c' || *call(up, s) != 'c' || *call(down, s) != 'a') return 1;
  }
  auto next = [](auto p) { return p; };   // no using-directive here
  return *r::call([&](auto p) { return next(p); }, s) == 'b' ? 0 : 2;
}
