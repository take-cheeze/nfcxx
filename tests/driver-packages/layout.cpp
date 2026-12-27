// Layout-compatible classes: the members that come from a base class count (protobuf's map iterators); the answers are gcc's.
#include <type_traits>
struct A { int *p; int b; };
struct D : A {};
struct DD : D {};
struct Empty {};
struct Empty2 {};
struct E1 : Empty {};
struct F : Empty { int *p; int b; };
struct F2 : Empty, Empty2 { int *p; int b; };
struct G : Empty, A {};
struct Other { int *q; int c; };
struct Uns { int *p; unsigned b; };
struct DUns : Uns {};
struct Member { A a; };
struct Mixed { int a; private: int b; };
struct DMixed : Mixed {};
struct Ints { int a, b; };
struct Virt { virtual void f(); int a; };
struct DVirt : Virt {};
struct Bits { int a : 3; int b : 5; };
struct DBits : Bits {};
struct Bits2 { int a : 3; int b : 6; };
union U { int a; char b; };
union U2 { char b; int a; };
template <class X, class Y, bool Want> constexpr bool is = std::is_layout_compatible_v<X, Y> == Want && std::is_layout_compatible_v<Y, X> == Want;
static_assert(is<D, A, true> && is<DD, A, true> && is<DD, D, true> && is<F, A, true> && is<F2, A, true> && is<F2, F, true> && is<G, A, true>);
static_assert(is<D, Other, true> && is<E1, Empty, true> && is<E1, Empty2, true> && is<DBits, Bits, true> && is<U, U2, true>);
static_assert(is<DUns, A, false> && is<DUns, D, false> && is<Member, A, false> && is<Member, D, false> && is<DMixed, Ints, false>);
static_assert(is<DVirt, Virt, false> && is<DBits, Bits2, false> && is<Empty, A, false>);
int main() {}
