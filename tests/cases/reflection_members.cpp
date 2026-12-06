// NFCXX-FLAGS: -std=c++26 -freflection
// EXPECT: 42
// C++26 static reflection (P2996) through nfcxx -freflection (docs/notes/reflection.md): members and offsets, an overload's
// address from a splice (&[:m:], a member pointer at run time), enumerators, annotations (P3394), substitute, and the
// std::meta::expand idiom (a lambda per element; `template for` over a range is tests/cases/reflection_expansion_and_lookup.cpp).
#include <meta>
#include <cstddef>
#include <new>
#include <string_view>
#include <vector>

using namespace std::meta;

struct tag { int v; };

struct S {
  int a;
  [[=tag{7}]] double b;
  char c;
  int twice() const { return 2 * a; }
  int add(int x) const { return a + x; }
  int add(int x, int y) const { return a + x + y; }
};

enum Color { red = 1, green = 4, blue = 16 };

template <class T, class... A> T make(A... a) { return T{a...}; }

// one value out of a member list (the vector itself cannot outlive the constant evaluation)
consteval info data_member(info t, std::size_t i) { return nonstatic_data_members_of(t, access_context::unchecked())[i]; }
consteval std::size_t data_member_count(info t) { return nonstatic_data_members_of(t, access_context::unchecked()).size(); }

int main() {
  int r = 0;
  // offsets and names, checked against offsetof
  if (offset_of(data_member(^^S, 1)).bytes != offsetof(S, b)) return 1;
  if (identifier_of(data_member(^^S, 2)) != "c") return 2;
  if (data_member_count(^^S) != 3) return 3;

  // the sum of the enumerators, one instantiation per enumerator
  int colors = 0;
  [:expand(enumerators_of(^^Color)):] >> [&]<info e> { colors += (int)[:e:]; };
  if (colors != 21) return 4;

  // an annotation's value
  static_assert(annotations_of_with_type(data_member(^^S, 1), ^^tag).size() == 1);
  static_assert(extract<tag>(annotations_of_with_type(data_member(^^S, 1), ^^tag)[0]).v == 7);

  // every overload of add through its own member pointer, taken from a splice
  S s{10, 0.5, 'x'};
  [:expand(members_of(^^S, access_context::unchecked())):] >> [&]<info m> {
    if constexpr (is_function(m) && identifier_of(m) == "add") {
      auto p = &[:m:];
      if constexpr (parameters_of(m).size() == 1) r += (s.*p)(1);   // 11
      else r += (s.*p)(1, 2);                                        // 13
    }
  };
  if (r != 24) return 5;

  // a std::meta::info kept in an object at run time (Path B: a null pointer, as EDG's lowering makes it)
  constexpr info twice = ^^S::twice;
  r += (s.*&[:twice:])();  // 20 -> 44
  // a function made by substitute
  constexpr auto mk = [:substitute(^^make, {^^S, ^^int}):];
  S t = mk(-2);
  return r + t.a;  // 42
}
