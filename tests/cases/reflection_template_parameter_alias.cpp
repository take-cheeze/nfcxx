// PATHB-ONLY: the reflection of a template parameter
// EXPECT: 0
// NFCXX-FLAGS: -std=c++26 -freflection
// `^^E` of a type template parameter is the type itself, never the alias that the argument was written with
#if __has_include(<meta>) && __GNUC__ >= 16
#include <meta>
enum class abc { q = 1 };
template <class T> struct ident { using type = T; };
template <class T> using by_member = typename ident<T>::type;
using longer_name = abc;
template <class E> consteval auto in_function() { return std::meta::identifier_of(^^E).size(); }
template <class E> constexpr auto in_variable = std::meta::identifier_of(^^E).size();
template <class E> struct in_class { static constexpr auto size = std::meta::identifier_of(^^E).size(); };
template <class E> consteval bool alias() { return std::meta::is_type_alias(^^E); }
static_assert(in_function<longer_name>() == 3 && in_variable<longer_name> == 3 && in_class<longer_name>::size == 3);
static_assert(in_function<by_member<abc>>() == 3 && in_variable<by_member<abc>> == 3 && in_class<by_member<abc>>::size == 3);
static_assert(!alias<longer_name>() && std::meta::is_type_alias(^^longer_name));
static_assert(std::meta::identifier_of(^^longer_name).size() == 11);
#endif
int main() { return 0; }
