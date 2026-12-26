// PATHB-ONLY: the default arguments of a constructor inherited through two classes, in a class that is open
// EXPECT: 0
// range-v3's adaptor mixins: the constraint of basic_mixin's constructor is a parameter with a default, which mixin inherits
// through a class in between. While another class was open, the class in between had not its defaults yet.
struct nil {};
template <class T> struct basic {
  T v{};
  basic() = default;
  template <class U = void> explicit basic(T const &t, nil = {}, int n = 1) : v(t + n) {}
};
template <class T> struct middle : basic<T> { middle() = default; using basic<T>::basic; };
template <class B> struct mixin : B { mixin() = default; using B::B; int k = 120; };
template <class B> struct outer : B { outer() = default; using B::B; };

struct open_class {
  static constexpr bool two = __is_constructible(mixin<middle<int>>, int);
  static constexpr bool three = __is_constructible(outer<mixin<middle<long>>>, long);
  static constexpr bool none = __is_constructible(outer<mixin<middle<char>>>, nil);
};
static_assert(open_class::two && open_class::three && !open_class::none, "");

int main() {
  mixin<middle<int>> m(4);
  outer<mixin<middle<long>>> o(6);
  return m.v == 5 && m.k == 120 && o.v == 7 && o.k == 120 ? 0 : 1;
}
