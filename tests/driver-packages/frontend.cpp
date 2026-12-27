// What the front end refused in xsimd, protobuf and abseil.
template <bool... V> struct Mask {
  constexpr unsigned mask() const { unsigned r = 0, b = 1; ((r |= V ? b : 0, b <<= 1), ...); return r; }
  constexpr Mask<!V...> operator!() const { return {}; }
  constexpr Mask<V...> operator&&(Mask) const { return {}; }
};
template <class T> constexpr Mask<sizeof(T) == 1, false> make() { return {}; }
template <class T> struct Check {
  static unsigned run() {
    constexpr auto z = make<T>();
    static_assert((!z).mask() == 2, "the class's operator!, not bool");
    static_assert((z && z).mask() == 1 && !!z.mask(), "the class's operator&&");
    static_assert(!(z.mask() == 2), "bool");
    return (!z).mask() + (!make<T>()).mask();
  }
};

// a lambda that is tried as a constant expression, with a base class cast of what it captured
struct VecBase { int n; };
struct Vec : VecBase { void push() { n++; } };
struct En { int v; };
struct De { const En *en; };
template <class V> struct Visitor : V {
  explicit Visitor(V v) : V(v) {}
  using V::operator();
  struct Eat { template <class T> Eat(T &&) {} };
  void operator()(Eat) const {}
};
template <class V> struct Visit {
  V visitor;
  void go(const En &e) { visitor(e); }
  void go(const De &d) { visitor(d); go(*d.en); }
};
template <class V> void visit(const De &d, V v) { Visit<Visitor<V>>{Visitor<V>(v)}.go(d); }
void collect(const De &d, Vec &out) { visit(d, [&](const En &) { out.VecBase::n++; out.push(); }); }

// T(s) of an aggregate, with an explicit conversion function
struct Base {};
struct Less : Base { bool operator()(int a, int b) const { return a < b; } };
struct Default { explicit operator Less() const { return {}; } };
struct Pair { Base b; int n; };
Less less(const Default &d) { return Less(d); }

int main() {
  En e{1};
  De d{&e};
  Vec v;
  v.n = 0;
  collect(d, v);
  Less l(Default{});
  Less m = static_cast<Less>(Default());
  return Check<char>::run() == 4 && v.n == 2 && less(Default())(1, 2) && l(3, 4) && !m(2, 1) ? 0 : 1;
}
