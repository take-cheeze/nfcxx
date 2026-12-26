// PATHB-ONLY: the static objects of reflection
// EXPECT: 0
// NFCXX-FLAGS: -std=c++26 -freflection
// std::define_static_string, _array and _object give one object per value, which can be a template argument
#if __has_include(<meta>) && __GNUC__ >= 16
#include <meta>
#include <string_view>
template <const char *N> struct S { static constexpr const char *value = N; static int n; };
template <const char *N> int S<N>::n = 0;
constexpr const char *a = std::define_static_string("abc"), *b = std::define_static_string("abc"), *c = std::define_static_string("abd");
static_assert(a == b && a != c);
static_assert(__is_same(S<a>, S<std::define_static_string("abc")>) && !__is_same(S<a>, S<c>));
struct X { int v; bool operator==(const X &) const = default; };
template <X x> constexpr const X *object() { return &x; }
static_assert(std::define_static_object(X{3}) == object<X{3}>());
template <class T> constexpr auto arr = std::define_static_array(std::string_view("hey"));
static_assert(arr<int>.size() == 3 && arr<int>[1] == 'e');
int main() {
  S<a>::n = 5;
  const char *p = S<b>::value;
  return S<std::define_static_string("abc")>::n - 5 + (p[2] != 'c') + (p[3] != 0) + (arr<int>[2] != 'y') + (std::define_static_object(X{8})->v - 8);
}
#else
int main() { return 0; }
#endif
