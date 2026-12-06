// NFCXX-FLAGS: -std=c++26 -freflection
// EXPECT: 42
// C++26 reflection through the front end fixes in docs/notes/reflection.md: `template for` over a range (an iterating
// expansion statement: a constexpr std::array, a C array, and std::define_static_array of a member list, in a function
// template too, with break and continue), ^^ of a name found through a using-directive or using-declaration, ^^T of a
// type template argument written as a splice, has_parent of a namespace, a consteval call as the argument of another
// consteval call in a lambda (which must not make the lambda an immediate function), template_of of an instance of a
// partial specialization (the primary template), and a ?: of class prvalues initializing a variable in a constant
// evaluation (a constructor's pointer into the object must not expire with the full-expression), and a consteval call as
// the argument of another in a consteval function (not an error left over for the next elided copy constructor).
#include <meta>
#include <array>
#include <functional>
#include <string>
#include <string_view>

using namespace std::meta;

struct P { int a = 1; int b = 2; int c = 3; };

// the sum of the data members of any class, member by member
template <class T> int sum_members(const T &t) {
  int s = 0;
  template for (constexpr info m : std::define_static_array(nonstatic_data_members_of(^^T, access_context::unchecked())))
    s += t.[:m:];
  return s;
}

namespace detail {
template <class T> int size() { return (int)sizeof(T); }
int twice(int x) { return 2 * x; }
}
using namespace detail;  // ^^size and ^^twice are found through the using-directive

struct Base { int v = 5; };
struct Derived : Base { using Base::v; };

namespace outer { namespace inner {} }

template <class T> std::size_t name_length() {
  return [] { return identifier_of(^^T).size(); }();  // ^^T where T came from typename[:...:]
}

// a ?: whose operands are std::string prvalues, then grown past the small-string buffer
consteval int grown(bool b)
{
  std::string d = b ? std::string("ab") : std::string("cde");
  for (int i = 0; i < 20; i++) d += 'x';
  return (int)d.size();
}
static_assert(grown(true) == 22 && grown(false) == 23);

template <class T> struct Box {};
template <class T> struct Box<T *> { T *p; };     // a partial specialization
Box<int *> boxed;                                 // instantiated from it
static_assert(template_of(^^Box<int *>) == ^^Box && template_arguments_of(^^Box<int *>)[0] == ^^int *);
std::function<int(int)> callback;
static_assert(template_of(dealias(^^std::function<int(int)>)) == ^^std::function);

// a consteval function whose consteval call has a consteval call (on its parameter) for an argument, then a class whose
// constructor copies a class parameter into a member
consteval bool a_class(info t) { return is_class_type(t); }
consteval bool returns_class(info f) { return !is_constructor(f) && a_class(return_type_of(f)); }
struct Holder {
  inline static int made = 0;
  P p;
  Holder(P q) : p(q) { made++; }
};
static_assert(!returns_class(^^grown));

consteval int length(std::string_view s) { return (int)s.size(); }
consteval std::string spelled(info e) { return std::string(identifier_of(e)); }
enum Color { red, green, blue };

int main() {
  int r = 0;

  // iterating expansion statements
  constexpr std::array<int, 4> a{1, 2, 3, 4};
  template for (int x : a) {
    if (x == 2) continue;
    if (x == 4) break;
    r += x;                                   // 1 + 3
  }
  static constexpr int c[] = {10, 20};
  template for (auto x : c) r += x;           // 34
  r += sum_members(P{});                      // 40
  if (r != 40) return 1;

  // names found through using-directives and using-declarations
  static_assert(^^size == ^^detail::size);
  static_assert(is_function_template(^^size));
  static_assert(^^twice == ^^detail::twice);
  static_assert(^^Derived::v == ^^Base::v);
  constexpr auto sz = substitute(^^size, {^^double});
  if ([:sz:]() != 8) return 2;

  // ^^T of a spliced template argument
  if (name_length<typename[:^^Derived:]>() != 7) return 3;
  static_assert(has_identifier(^^typename[:^^Base:]));

  // the parents of namespaces
  static_assert(has_parent(^^outer::inner) && parent_of(^^outer::inner) == ^^outer);
  static_assert(has_parent(^^std) && parent_of(^^std) == ^^::);
  static_assert(!has_parent(^^::));

  // consteval calls nested in a lambda: each element's name is a constant, the lambda stays a run-time function
  int letters = 0, *p = &letters;
  [:expand(enumerators_of(^^Color)):] >> [&]<info e> { *p += length(spelled(e)); };
  if (letters != 12) return 4;                // red green blue

  if (Holder(P{}).p.c != 3 || Holder::made != 1) return 5;

  return r + 2;                               // 42
}
