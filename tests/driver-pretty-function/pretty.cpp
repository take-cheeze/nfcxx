// __PRETTY_FUNCTION__ is GCC's text, byte for byte: libraries cut names out of it at fixed places (magic_enum: str + 54)
#include <cstddef>
#include <cstdio>
enum class C { a, b };
enum U { x, y };
using Q = C;
template <class T> using Id = T;
template <int N> struct Scope { enum class Lazy : unsigned { None = 0, A = 1, B = 4 }; enum In { i0, i1 = 5 }; enum class Undefined : int; };
namespace n { struct Q {}; struct S { enum K { k0 }; }; }
template <auto V> constexpr auto n1() noexcept { return __PRETTY_FUNCTION__; }
template <auto... V> constexpr const char *nb() { return __PRETTY_FUNCTION__; }
template <class T, T V> constexpr auto one() { return __PRETTY_FUNCTION__; }
template <class T, T... V> void many(T, const T &) { std::puts(__PRETTY_FUNCTION__); }
template <class E, E... V> struct H {
  static constexpr const char *f(int) { return __PRETTY_FUNCTION__; }
  template <int N> void g() const { std::puts(__PRETTY_FUNCTION__); }
};
template <class T, unsigned long N, bool B, char Ch> void tt() { std::puts(__PRETTY_FUNCTION__); }
template <class T> void t() { std::puts(__PRETTY_FUNCTION__); }
template <class E> void through() { std::puts(nb<static_cast<E>(0), static_cast<E>(1), static_cast<E>(9), E{}>()); }   // values made by a cast
#if __cplusplus >= 202002L
template <class E, E V> consteval auto now() { return __PRETTY_FUNCTION__; }
#else
template <class E, E V> constexpr auto now() { return __PRETTY_FUNCTION__; }
#endif
template <class T> struct Box {};
int *plain(const char *const *, int (&)[3], unsigned short, ...) { std::puts(__PRETTY_FUNCTION__); return nullptr; }
struct M { M &operator*() { std::puts(__PRETTY_FUNCTION__); return *this; } operator int *() { std::puts(__PRETTY_FUNCTION__); return nullptr; } };
int main() {
  std::puts(n1<C::a>()); std::puts(n1<C(7)>());
  std::puts(nb<C::a, C(7), C::b>()); std::puts(nb<x, y, U(9), n::S::k0>()); std::puts(nb<1, 2u, 3l, 'c', true, nullptr>()); std::puts(nb<>());
  std::puts(one<C, C::a>()); std::puts(one<C, C(-2)>()); std::puts(one<unsigned long, 5>()); std::puts(one<int, -3>());
  many<int, 1, 2>(1, 2);
  std::puts(H<C, C::a, C(3)>::f(1)); H<U>().g<3>();
  tt<n::Q, 3, false, 'x'>();
  through<C>(); through<Q>(); through<Id<C>>(); through<Scope<1>::Lazy>(); through<Scope<2>::In>(); through<Scope<3>::Undefined>();
  std::puts(now<C, C::b>());
  t<long>(); t<unsigned short>(); t<unsigned long long>(); t<signed char>(); t<long double>(); t<__int128>(); t<unsigned __int128>(); t<char32_t>();
  t<int[3]>(); t<int (*)(char, ...)>(); t<int (&)[2]>(); t<const volatile int *const>(); t<int M::*>(); t<void (M::*)(int) const>(); t<const char **&&>(); t<int *(int *)>(); t<int *(*)(int *)>(); t<int *(M::*)()>(); t<char *(&)[2]>();
  t<Box<Box<const char *>>>(); t<Box<Scope<1>::Lazy>>();
  int a[3]; plain(nullptr, a, 1); M m; *m; (void)static_cast<int *>(m);
}
