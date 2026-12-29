# core: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# Expected positions are clang-tidy 23's.

# core_case LABEL CHECK FILE EXPECTED-LINE:COL... [-- semantic]
core_case() {
  local check="$1" file="$2" sem="$3" want="$4" got
  got=$("$BIN" "--checks=-*,$check" "$file" $sem 2>&1 | grep -F "[$check]" | grep -F "/$(basename "$file"):" |
    sed -E 's/^[^:]*:([0-9]+):([0-9]+):.*/\1:\2/' | sort -t: -k1,1n -k2,2n | tr '\n' ' ' || true)
  assert_eq "$check in $(basename "$file")" "${got% }" "$want"
}

mkdir -p "$TMP/core"

cat > "$TMP/core/c.cc" <<'CORE_EOF'
#include "z.h"
#ifdef __cplusplus
#include <vector>
#include "llvm/X.h"
#endif
#include "a.h"
#define F 1
#include "gtest/g.h"
#include "b.h"
/* c */
#include "a.h"
CORE_EOF
core_case llvm-include-order "$TMP/core/c.cc" "" \
  "3:1 8:1"

cat > "$TMP/core/isa.cc" <<'CORE_EOF'
namespace llvm {
template <class X, class Y> bool isa(Y *);
template <class X, class Y> X *cast(Y *);
template <class X, class Y> X *dyn_cast(Y *);
template <class X, class Y> X *cast_or_null(Y *);
template <class X, class Y> X *dyn_cast_or_null(Y *);
template <class X, class Y> bool isa_and_nonnull(Y *);
}
using namespace llvm;
struct B {}; struct D : B { int v; };
B *get();
void use(D *);
void f(B *b) {
  if (auto x = cast<D>(b)) {}
  if (auto *y = llvm::cast<D>(get())) {}
  while (auto z = cast<D>(b)) {}
  for (; auto w = cast<D>(b);) {}
  do {} while (cast<D>(b));
  if (cast<D>(b)) {}
  if (auto x = dyn_cast<D>(b)) {}
  if (b && isa<D>(b)) {}
  if (b != nullptr && isa<D>(b)) {}
  if (b && cast<D>(b)) {}
  if (b && dyn_cast<D>(b)) {}
  if (b && isa<D>(get())) {}
  if (b && cast<D>(b)->v) {}
  bool q = b && isa<D>(b);
  bool q2 = b && dyn_cast<D>(b) != nullptr;
  if (dyn_cast<D>(b)) {}
  bool q3 = dyn_cast<D>(b);
  if (dyn_cast_or_null<D>(b)) {}
  return void(b && b && isa<D>(b));
}
void g(B &r, B *b) {
  bool q = &r && isa<D>(&r);
  if (get() && isa<D>(get())) {}
  if (isa<D>(b) && b) {}
  int i = 0;
  if (i && isa<D>(b)) {}
}
struct H { B *p; void m() { if (p && isa<D>(p)) {} if (this->p && isa<D>(this->p)) {} } };
CORE_EOF
core_case llvm-prefer-isa-or-dyn-cast-in-conditionals "$TMP/core/isa.cc" "" \
  "14:16 15:23 16:19 17:19 18:16 19:7 21:7 23:7 24:7 27:12 29:7"

cat > "$TMP/core/isa2.cc" <<'CORE_EOF'
namespace llvm {
template <class X, class Y> bool isa(Y *);
template <class X, class Y> X *cast(Y *);
template <class X, class Y> X *dyn_cast(Y *);
template <class X, class Y> X *cast_or_null(Y *);
template <class X, class Y> X *dyn_cast_or_null(Y *);
template <class X, class Y> X *cast_if_present(Y *);
}
using namespace llvm;
struct B { template <class T> T *cast(); template <class T> T *dyn_cast(); B *p; }; struct D : B { int v; };
B *gb; B *mk();
void f(B *b, bool c) {
  if (!cast<D>(b)) {}
  if (b->cast<D>()) {}
  if (b->dyn_cast<D>()) {}
  while (dyn_cast<D>(b)) {}
  for (; dyn_cast<D>(b);) {}
  do {} while (dyn_cast<D>(b));
  if (int q = 0; cast<D>(b)) {}
  int x = cast<D>(b) ? 1 : 2;
  if (((cast<D>(b)))) {}
  if (cast_or_null<D>(b)) {}
  if (b && cast_or_null<D>(b)) {}
  if (b && dyn_cast_or_null<D>(b)) {}
  if (b && cast_if_present<D>(b)) {}
  if (gb && isa<D>(gb)) {}
  if (c && b && isa<D>(b)) {}
  if (c || b && isa<D>(b)) {}
  if (b && isa<D>(b) && c) {}
  if (b && llvm::isa<D>(b)) {}
  if (b && isa<D, B>(b)) {}
  if (b && (isa<D>(b))) {}
  if ((b) && isa<D>(b)) {}
  if (auto *d = cast<D>(b); d) {}
  if (b->p && isa<D>(b->p)) {}
  switch (auto *d = cast<D>(b); d->v) {}
  if (cast<D>(b) != nullptr) {}
}
CORE_EOF
core_case llvm-prefer-isa-or-dyn-cast-in-conditionals "$TMP/core/isa2.cc" "" \
  "16:10 17:10 18:16 19:18 23:7 24:7 26:7 28:12 29:7 30:7 31:7"

cat > "$TMP/core/fmt.cc" <<'CORE_EOF'
namespace llvm {
struct formatv_object_base {};
template <class... A> formatv_object_base formatv(const char *, A &&...);
template <class... A> formatv_object_base formatv(bool, const char *, A &&...);
class Error {}; struct error_code {};
template <class... A> Error createStringErrorV(const char *, A &&...);
}
using llvm::formatv;
#define FMT "{0} {1}"
void f(int a, const char *p) {
  formatv("{0}", a);
  formatv("{0} {1}", a);
  formatv("{0}", a, a);
  formatv("{1}", a, a);
  formatv("{0} {2}", a, a, a);
  formatv("{} {}", a, a);
  formatv("{} {0}", a);
  formatv("{0} {}", a, a);
  formatv("{{0}} {0}", a);
  formatv("{{", a);
  formatv("plain");
  formatv("plain", a);
  formatv("{0,10} {1:x}", a, a);
  formatv("{0} {0}", a);
  formatv(FMT, a);
  formatv("{0} " "{1}", a);
  formatv(p, a);
  llvm::formatv(false, "{1}", a);
  formatv("{ 0 }", a);
  formatv("{0:{1}}", a);
  formatv("{a}", a);
}
CORE_EOF
core_case llvm-formatv-string "$TMP/core/fmt.cc" "" \
  "12:11 13:21 14:18 15:25 17:11 18:11 20:17 22:20 25:11 26:11 28:24 31:11"

cat > "$TMP/core/ts2.cc" <<'CORE_EOF'
namespace llvm {
template <class T, class R> struct TypeSwitch {
  TypeSwitch(T);
  template <class X, class F> TypeSwitch &Case(F &&) { return *this; }
  template <class F> TypeSwitch &Case(F &&) { return *this; }
};
}
namespace ns { struct D {}; }
struct B {};
using llvm::TypeSwitch;
void f(B *b) {
  TypeSwitch<B *, void> sw(b);
  sw.Case<ns::D>([](ns::D *) {});
  sw.Case<ns::D>([](const ns::D &d) {});
  sw.Case<ns::D>([](auto &d) {});
  sw.Case<ns::D>([](const auto *d) {});
  sw.Case<ns::D>([](auto &&d) {});
  sw.Case<ns::D>([](ns::D d) {});
  using ns::D;
  sw.Case<D>([](ns::D *d) {});
  sw.Case<ns::D>([&](D *d) -> void {});
  sw.template Case<ns::D>([](D *d) mutable {});
}
CORE_EOF
core_case llvm-type-switch-case-types "$TMP/core/ts2.cc" "" \
  "13:6 14:6 15:6 16:6 17:6 18:6 20:6 21:6 22:15"

cat > "$TMP/core/ranges.cc" <<'CORE_EOF'
namespace std {
template <class T> struct vector { T *begin(); T *end(); const T *begin() const; const T *end() const; const T *cbegin() const; const T *cend() const; T *rbegin(); T *rend(); unsigned size() const; };
template <class I, class T> I find(I, I, const T &);
template <class I, class P> I find_if(I, I, P);
template <class I, class P> I find_if_not(I, I, P);
template <class I, class P> bool all_of(I, I, P);
template <class I, class P> bool any_of(I, I, P);
template <class I, class P> bool none_of(I, I, P);
template <class I, class F> F for_each(I, I, F);
template <class I> void sort(I, I);
template <class I, class C> void sort(I, I, C);
template <class I> void stable_sort(I, I);
template <class I, class O> O copy(I, I, O);
template <class I, class O, class P> O copy_if(I, I, O, P);
template <class I, class T> long count(I, I, const T &);
template <class I, class P> long count_if(I, I, P);
template <class I, class T> void fill(I, I, const T &);
template <class I, class T> void replace(I, I, const T &, const T &);
template <class I, class O, class F> O transform(I, I, O, F);
template <class I, class T> I remove(I, I, const T &);
template <class I, class P> I remove_if(I, I, P);
template <class I> void reverse(I, I);
template <class I> I unique(I, I);
template <class I, class T> bool binary_search(I, I, const T &);
template <class I, class T> I lower_bound(I, I, const T &);
template <class I, class T> I upper_bound(I, I, const T &);
template <class I> I max_element(I, I);
template <class I> I min_element(I, I);
template <class I, class J> bool equal(I, I, J);
template <class I, class J> bool equal(I, I, J, J);
template <class I, class T> T accumulate(I, I, T);
template <class I> bool is_sorted(I, I);
template <class I, class P> I partition(I, I, P);
template <class I, class P> I stable_partition(I, I, P);
template <class I, class P> bool is_partitioned(I, I, P);
template <class I> bool next_permutation(I, I);
template <class I, class T> void iota(I, I, T);
template <class I> void shuffle(I, I, int);
template <class I, class J> bool is_permutation(I, I, J);
template <class I, class J> bool includes(I, I, J, J);
template <class I> void random_shuffle(I, I);
template <class I> void make_heap(I, I);
template <class I, class J> I search(I, I, J, J);
template <class I, class J> I find_first_of(I, I, J, J);
template <class I, class J> struct pair2{}; template <class I, class J> pair2<I,J> mismatch(I, I, J);
template <class C> auto begin(C &c) -> decltype(c.begin()) { return c.begin(); }
template <class C> auto end(C &c) -> decltype(c.end()) { return c.end(); }
template <class T> T min(T, T);
}
void f(std::vector<int> &v, std::vector<int> &w, int *out) {
  std::find(v.begin(), v.end(), 1);
  std::find_if(v.begin(), v.end(), [](int) { return true; });
  std::find_if_not(v.begin(), v.end(), [](int) { return true; });
  std::all_of(v.begin(), v.end(), [](int) { return true; });
  std::any_of(std::begin(v), std::end(v), [](int) { return true; });
  std::none_of(v.cbegin(), v.cend(), [](int) { return true; });
  std::for_each(v.begin(), v.end(), [](int) {});
  std::sort(v.begin(), v.end());
  std::sort(v.begin(), v.end(), [](int,int) { return true; });
  std::stable_sort(v.begin(), v.end());
  std::copy(v.begin(), v.end(), out);
  std::copy_if(v.begin(), v.end(), out, [](int) { return true; });
  std::count(v.begin(), v.end(), 1);
  std::count_if(v.begin(), v.end(), [](int) { return true; });
  std::fill(v.begin(), v.end(), 1);
  std::replace(v.begin(), v.end(), 1, 2);
  std::transform(v.begin(), v.end(), out, [](int a) { return a; });
  std::remove(v.begin(), v.end(), 1);
  std::remove_if(v.begin(), v.end(), [](int) { return true; });
  std::reverse(v.begin(), v.end());
  std::unique(v.begin(), v.end());
  std::binary_search(v.begin(), v.end(), 1);
  std::lower_bound(v.begin(), v.end(), 1);
  std::upper_bound(v.begin(), v.end(), 1);
  std::max_element(v.begin(), v.end());
  std::min_element(v.begin(), v.end());
  std::equal(v.begin(), v.end(), w.begin());
  std::equal(v.begin(), v.end(), w.begin(), w.end());
  std::accumulate(v.begin(), v.end(), 0);
  std::is_sorted(v.begin(), v.end());
  std::partition(v.begin(), v.end(), [](int) { return true; });
  std::stable_partition(v.begin(), v.end(), [](int) { return true; });
  std::is_partitioned(v.begin(), v.end(), [](int) { return true; });
  std::next_permutation(v.begin(), v.end());
  std::iota(v.begin(), v.end(), 0);
  std::shuffle(v.begin(), v.end(), 0);
  std::is_permutation(v.begin(), v.end(), w.begin());
  std::includes(v.begin(), v.end(), w.begin(), w.end());
  std::random_shuffle(v.begin(), v.end());
  std::make_heap(v.begin(), v.end());
  std::search(v.begin(), v.end(), w.begin(), w.end());
  std::find_first_of(v.begin(), v.end(), w.begin(), w.end());
  std::mismatch(v.begin(), v.end(), w.begin());
  std::find(v.rbegin(), v.rend(), 1);
  std::find(v.begin(), w.end(), 1);
  std::find(v.begin() + 1, v.end(), 1);
  std::min(1, 2);
  int a[3];
  std::sort(a, a + 3);
  std::sort(std::begin(a), std::end(a));
}
CORE_EOF
core_case llvm-use-ranges "$TMP/core/ranges.cc" "" \
  "51:3 52:3 53:3 54:3 55:3 56:3 57:3 60:3 61:3 62:3 63:3 64:3 65:3 66:3 67:3 69:3 71:3 72:3 73:3 74:3 75:3 76:3 78:3 79:3 80:3 81:3 88:3 91:3"

cat > "$TMP/core/r2.cc" <<'CORE_EOF'
namespace std {
template <class T> struct vector { T *begin(); T *end(); };
template <class I, class...A> int partition_point(I, I, A...);
template <class I, class...A> int adjacent_find(I, I, A...);
template <class I, class...A> int replace_copy(I, I, A...);
template <class I, class...A> int replace_copy_if(I, I, A...);
template <class I, class...A> int remove_copy(I, I, A...);
template <class I, class...A> int remove_copy_if(I, I, A...);
template <class I, class...A> int replace_if(I, I, A...);
template <class I, class...A> int reverse_copy(I, I, A...);
template <class I, class...A> int unique_copy(I, I, A...);
template <class I, class...A> int uninitialized_copy(I, I, A...);
template <class I, class...A> int partition_copy(I, I, A...);
template <class I, class...A> int minmax_element(I, I, A...);
template <class I, class...A> int reduce(I, I, A...);
template <class I, class...A> int generate(I, I, A...);
template <class I, class...A> int equal_range(I, I, A...);
template <class I, class...A> int rotate(I, I, A...);
template <class I, class...A> int sample(I, I, A...);
template <class I, class...A> int equal(I, I, A...);
template <class I, class...A> int sort(I, I, A...);
template <class I, class...A> int is_heap(I, I, A...);
template <class I, class...A> int for_each_n(I, I, A...);
template <class I, class...A> int find_end(I, I, A...);
template <class I, class...A> int lexicographical_compare(I, I, A...);
template <class I, class...A> int uninitialized_fill(I, I, A...);
template <class I, class...A> int nth_element(I, I, A...);
template <class T, int N> T *begin(T (&a)[N]);
template <class T, int N> T *end(T (&a)[N]);
}
using V = std::vector<int>;
void f(V v, V w, int *o) {
std::partition_point(v.begin(), v.end(), 0);
std::adjacent_find(v.begin(), v.end());
std::replace_copy(v.begin(), v.end(), o, 1, 2);
std::replace_copy_if(v.begin(), v.end(), o, 1, 2);
std::remove_copy(v.begin(), v.end(), o, 1);
std::remove_copy_if(v.begin(), v.end(), o, 1);
std::replace_if(v.begin(), v.end(), 1, 2);
std::reverse_copy(v.begin(), v.end(), o);
std::unique_copy(v.begin(), v.end(), o);
std::uninitialized_copy(v.begin(), v.end(), o);
std::partition_copy(v.begin(), v.end(), o, o, 1);
std::minmax_element(v.begin(), v.end());
std::reduce(v.begin(), v.end(), 1);
std::generate(v.begin(), v.end(), 1);
std::equal_range(v.begin(), v.end(), 1);
std::rotate(v.begin(), o, v.end());
std::sample(v.begin(), v.end(), o, 1, 1);
std::equal(v.begin(), v.end(), o);
std::sort(v.begin(), v.end());
std::is_heap(v.begin(), v.end());
std::find_end(v.begin(), v.end(), w.begin(), w.end());
std::lexicographical_compare(v.begin(), v.end(), w.begin(), w.end());
std::uninitialized_fill(v.begin(), v.end(), 1);
int a[3];
std::adjacent_find(std::begin(a), std::end(a));
std::adjacent_find(a, a+3);
using namespace std;
adjacent_find(v.begin(), v.end());
(std::adjacent_find)(v.begin(), v.end());
}
CORE_EOF
core_case llvm-use-ranges "$TMP/core/r2.cc" "" \
  "33:1 34:1 35:1 36:1 42:1 57:1 60:1 61:1"

cat > "$TMP/core/vu.cc" <<'CORE_EOF'
namespace llvm {
template <class T> struct SmallVector {};
template <class R> SmallVector<int> to_vector(R &&);
template <unsigned N, class R> SmallVector<int> to_vector(R &&);
template <class R, class F> R map_range(R &&, F);
template <class R, class F> R make_filter_range(R &&, F);
template <class R, class F> SmallVector<int> map_to_vector(R &&, F);
template <class R, class F> SmallVector<int> filter_to_vector(R &&, F);
}
struct V {};
void f(V v) {
  auto f = [](int a) { return a; };
  auto a = llvm::to_vector(llvm::map_range(v, f));
  auto b = llvm::to_vector(llvm::make_filter_range(v, f));
  auto c = llvm::to_vector<4>(llvm::map_range(v, f));
  auto d = llvm::to_vector(v);
  using namespace llvm;
  auto e = to_vector(map_range(v, f));
  auto g = to_vector<8>(make_filter_range(v, f));
}
CORE_EOF
core_case llvm-use-vector-utils "$TMP/core/vu.cc" "" \
  "13:12 14:12 15:12 18:12 19:12"

cat > "$TMP/core/fwd.cc" <<'CORE_EOF'
namespace std {
template <class T> struct remove_reference { typedef T type; };
template <class T> struct remove_reference<T&> { typedef T type; };
template <class T> struct remove_reference<T&&> { typedef T type; };
template <class T> T &&forward(typename remove_reference<T>::type &t);
template <class T> typename remove_reference<T>::type &&move(T &&t);
template <class T> struct vector { void push_back(T &&); void push_back(const T &); };
}
void g(...);
template <class T> void a(T &&x) { g(x); }
template <class T> void b(T &&x) { g(std::forward<T>(x)); }
template <class T> void c(T &&x) { g(std::move(x)); }
template <class T> void d(const T &&x) { g(x); }
template <class... T> void e(T &&...x) { g(x...); }
template <class... T> void f(T &&...x) { g(std::forward<T>(x)...); }
template <class T> void h(T &&) {}
template <class T> void i(T &&x) = delete;
template <class T> void j(T &&x);
template <class T> struct S { void m(T &&x) { g(x); } template <class U> void n(U &&u) { g(u); } };
void k(auto &&x) { g(x); }
template <class T> void l(T &&x) { x.foo(); }
template <class T> void m(T &&x) { auto y = std::forward<T>(x); }
template <class T> void n(T &&x) { g([&] { g(std::forward<T>(x)); }); }
template <class T> void o(T &&x) { g([x = std::forward<T>(x)] {}); }
template <class T> void p(T &&x) { decltype(x) y; }
template <class T> void q(T &&x) { g(static_cast<T &&>(x)); }
template <class T> void r(T &&x) { g(std::forward<decltype(x)>(x)); }
template <class T> struct U { U(T &&v) : t(v) {} T t; };
struct V { template <class T> V(T &&v) { g(v); } };
void s() { auto lam = [](auto &&z) { g(z); }; }
template <class T> void t(T &&x) { forward<T>(x); }
template <class T> void u(T &&x) { g(x.first, std::forward<T>(x).second); }
template <class T> void v(T &&x) { g(std::forward<T>(x).second); }
template <class T> void w(T &&x, T &&y) { g(std::forward<T>(x), y); }
template <class T> void z(T &&x) { g(sizeof(x)); }
CORE_EOF
core_case cppcoreguidelines-missing-std-forward "$TMP/core/fwd.cc" "" \
  "10:31 12:31 14:37 19:85 21:31 25:31 26:31 29:37 31:31 34:38 35:31"

cat > "$TMP/core/mv.cc" <<'CORE_EOF'
namespace std {
template <class T> struct remove_reference { typedef T type; };
template <class T> struct remove_reference<T&> { typedef T type; };
template <class T> struct remove_reference<T&&> { typedef T type; };
template <class T> T &&forward(typename remove_reference<T>::type &t);
template <class T> typename remove_reference<T>::type &&move(T &&t);
}
struct Obj { Obj(); Obj(const Obj &); Obj(Obj &&); Obj &operator=(Obj &&); int m; };
void g(...);
void a(Obj &&x) { g(x); }
void b(Obj &&x) { g(std::move(x)); }
void c(Obj &&x) { Obj y = std::move(x); }
void d(Obj &&) {}
void e(Obj &&x) {}
void f(const Obj &&x) { g(x); }
void h(Obj &&x) = delete;
void i(Obj &&x);
struct S { Obj o; S(Obj &&v) : o(v) {} S(int, Obj &&v) : o(std::move(v)) {} S(S &&other) : o(other.o) {} S &operator=(S &&other) { return *this; } virtual void vm(Obj &&v) {} };
void j(Obj &&x) { g(std::move(x.m)); }
void k(Obj &&x) { g([x = std::move(x)] {}); }
void l(Obj &&x) { g([&] { g(std::move(x)); }); }
void m(Obj &&x) { g(static_cast<Obj &&>(x)); }
void n(Obj &&x) { g(std::forward<Obj>(x)); }
template <class T> void o(T &&x) { g(x); }
template <class T> struct U { void m(T &&x) { g(x); } };
template <class T> void p(U<T> &&x) { g(x); }
using RR = Obj &&;
void q(RR x) { g(x); }
void r() { auto lam = [](Obj &&z) { g(z); }; }
void s(Obj &&x) { if (false) x = Obj(); }
void t(int &&x) { g(x); }
void u(Obj &&x, Obj &&y) { g(std::move(x), y); }
void v(Obj &&x) { sizeof(std::move(x)); }
void w(Obj &&x) { decltype(std::move(x)) *z; }
void y(Obj (&&x)[3]) { g(x); }
void (*fp)(Obj &&x);
CORE_EOF
core_case cppcoreguidelines-rvalue-reference-param-not-moved "$TMP/core/mv.cc" "" \
  "10:14 13:14 14:14 18:27 18:170 19:14 22:14 23:14 25:42 26:34 29:32 30:14 31:14 32:23 33:14 34:14 35:15"

cat > "$TMP/core/simd.cc" <<'CORE_EOF'
typedef long long __m128i __attribute__((vector_size(16)));
typedef float __m128 __attribute__((vector_size(16)));
__m128i _mm_add_epi32(__m128i, __m128i);
__m128 _mm_add_ps(__m128, __m128);
__m128 _mm_load_ps(const float *);
__m128 _mm_max_ps(__m128, __m128);
__m128 _mm_sqrt_ps(__m128);
__m128 _mm256_add_ps(__m128, __m128);
int _mm_foo(int);
void f(__m128 a, __m128i b, const float *p) {
  _mm_add_ps(a, a);
  _mm_add_epi32(b, b);
  _mm_load_ps(p);
  _mm_max_ps(a, a);
  _mm_sqrt_ps(a);
  _mm256_add_ps(a, a);
  _mm_foo(1);
}
CORE_EOF
core_case portability-simd-intrinsics "$TMP/core/simd.cc" "" \
  "11:3 12:3 14:3 16:3"

cat > "$TMP/core/twine.cc" <<'CORE_EOF'
namespace llvm {
class Twine { public: Twine(const char *); Twine(const Twine&)=default; Twine concat(const Twine&) const; };
inline Twine operator+(const Twine &a, const Twine &b) { return a.concat(b); }
}
using llvm::Twine;
void use(const Twine &);
llvm::Twine global = "g";
static const Twine sglobal("abc");
struct S { Twine member; };
void f(const Twine &p, Twine byval) {
  Twine t = "a";
  Twine u("x");
  llvm::Twine v = t + "b";
  const Twine w{"y"};
  Twine &r = t;
  const Twine &cr = "z";
  Twine *ptr = &t;
  auto a = t + "q";
  use(t);
}
CORE_EOF
core_case llvm-twine-local "$TMP/core/twine.cc" "-- -std=c++20" \
  "7:13 13:15 18:8"

cat > "$TMP/core/twine2.cc" <<'CORE_EOF'
namespace llvm {
class Twine { public: Twine(const char *); Twine(const Twine&)=default; Twine concat(const Twine&) const; };
inline Twine operator+(const Twine &a, const Twine &b) { return a.concat(b); }
Twine innerg = "g";
}
using namespace llvm;
void use(const Twine &);
static const Twine sglobal("abc");
Twine mk(const char *);
void f(const Twine &p, Twine byval) {
  Twine t = "a";
  Twine u("x");
  Twine v = t + "b";
  const Twine w{"y"};
  Twine &r = t;
  const Twine &cr = "z";
  Twine *ptr = &t;
  auto x = mk("q");
  auto &y = t;
  decltype(t) z = t;
  static Twine st = "s";
  if (Twine c = t; true) {}
}
CORE_EOF
core_case llvm-twine-local "$TMP/core/twine2.cc" "-- -std=c++20" \
  "4:7 8:20 11:9 12:9 13:9 14:15 18:8 21:16 22:13"

cat > "$TMP/core/unsigned.cc" <<'CORE_EOF'
namespace llvm {
class Register { unsigned R; public: Register(unsigned r=0):R(r){} operator unsigned() const {return R;} };
}
llvm::Register get();
struct M { llvm::Register reg; llvm::Register getReg(int) const; };
void use(unsigned);
void f(M m, llvm::Register p) {
  unsigned a = get();
  unsigned int b = m.reg;
  unsigned c = m.getReg(0), d = p;
  const unsigned e = get();
  unsigned &&g = get();
  int h = get();
  unsigned long i = get();
  unsigned j = p + 1;
  unsigned k = 0; k = get();
  auto l = get();
  unsigned n = static_cast<unsigned>(p);
  unsigned o{get()};
  unsigned q(p);
  for (unsigned r = get(); r; ) {}
  if (unsigned s = m.reg) {}
}
CORE_EOF
core_case llvm-prefer-register-over-unsigned "$TMP/core/unsigned.cc" "-- -std=c++20" \
  "8:12 10:12 11:18 21:17"

cat > "$TMP/core/cmake.cc" <<'CORE_EOF'
namespace llvm { class Register { unsigned R; public: Register(unsigned r=0):R(r){} operator unsigned() const {return R;} }; class MCRegister { public: operator unsigned() const; }; }
llvm::Register get(); llvm::MCRegister mc();
template <class T> struct V { T &operator[](int); };
void f(V<llvm::Register> &v, const llvm::Register &cr, llvm::Register *p, llvm::Register r) {
  unsigned a = get();
  unsigned b = v[0];
  unsigned c = cr;
  unsigned d = *p;
  unsigned e = mc();
  unsigned g = (get());
  unsigned h = true ? get() : get();
  unsigned i = r;
  unsigned j = get(), k = get();
  unsigned l(get());
}
using llvm::Register; Register g2();
void g() { unsigned q = g2(); }
CORE_EOF
core_case llvm-prefer-register-over-unsigned "$TMP/core/cmake.cc" "-- -std=c++20" \
  "5:12 10:12 11:12 13:12 13:23 14:12"

cat > "$TMP/core/anon.cc" <<'CORE_EOF'
namespace {
void f() {}
int g(int x) { return x; }
static void already() {}
int var = 1;
const int cvar = 2;
struct S { void m() {} static void sm() {} };
class C {};
enum E { A };
template <class T> void tf(T) {}
void decl();
inline void inl() {}
constexpr int cf() { return 1; }
int operator+(S, S) { return 0; }
namespace inner { void in_nested() {} }
extern "C" void ec() {}
static int svar = 3;
thread_local int tl;
int x1, x2;
}
namespace named { namespace { void in_named_anon() {} int v2; } }
void use() { f(); }
CORE_EOF
core_case llvm-prefer-static-over-anonymous-namespace "$TMP/core/anon.cc" "-- -std=c++20" \
  "2:6 3:5 4:13 10:25 12:13 13:15 14:5 15:24 16:17 21:36"

cat > "$TMP/core/casts.cc" <<'CORE_EOF'
namespace llvm {
template <class X, class Y> X &cast(Y &);
template <class X, class Y> X *cast(Y *);
template <class X, class Y> X *dyn_cast(Y *);
template <class X, class Y> X *cast_or_null(Y *);
template <class X, class Y> X *cast_if_present(Y *);
template <class X, class Y> X *dyn_cast_or_null(Y *);
template <class X, class Y> X *dyn_cast_if_present(Y *);
}
using namespace llvm;
struct A {}; struct B : A {}; struct C : B {};
A *geta(); B *getb();
void f(A *a, B *b, C *c, const B *cb, B &r) {
  cast<B>(b);
  cast<A>(b);
  llvm::cast<B>(a);
  dyn_cast<B>(b);
  cast_or_null<B>(getb());
  cast_if_present<A>(c);
  dyn_cast_or_null<B>(b);
  dyn_cast_if_present<A>(b);
  cast<B>(cb);
  cast<B>(r);
  cast<A>(r);
  auto *x = cast<const B>(b);
  auto *y = cast<const B>(cb);
  cast<C>(c);
}
template <class T> void t(B *b, T *tt) { cast<A>(b); cast<B>(tt); cast<T>(tt); }
void u(B *b, C *c) { t<B>(b, b); }
CORE_EOF
core_case llvm-redundant-casting "$TMP/core/casts.cc" "-- -std=c++20" \
  "14:3 15:3 17:3 18:3 19:3 20:3 21:3 22:3 23:3 24:3 25:13 26:13 27:3 29:42"

cat > "$TMP/core/mlir.cc" <<'CORE_EOF'
namespace mlir {
class Location {};
struct Value {};
class OpBuilder {
public:
  template <class OpTy, class... A> OpTy create(Location loc, A &&...a);
  int create(int);
};
class ImplicitLocOpBuilder : public OpBuilder {
public:
  template <class OpTy, class... A> OpTy create(A &&...a);
};
struct PatternRewriter : OpBuilder {};
struct AddOp { static AddOp create(OpBuilder &, Location, Value, Value); };
struct MulOp { template <class... A> static MulOp create(A &&...); };
struct ModuleOp {};
}
using namespace mlir;
void f(OpBuilder &b, OpBuilder *p, ImplicitLocOpBuilder &ib, PatternRewriter &rw, Location loc, Value v) {
  b.create<AddOp>(loc, v, v);
  p->create<AddOp>(loc, v, v);
  ib.create<AddOp>(v, v);
  rw.create<mlir::AddOp>(loc, v, v);
  auto x = b.create<MulOp>(loc);
  b.create(1);
  b.template create<ModuleOp>(loc);
  struct S { OpBuilder b; OpBuilder &get(); } s;
  s.b.create<AddOp>(loc, v, v);
  s.get().create<AddOp>(loc, v, v);
}
CORE_EOF
core_case llvm-use-new-mlir-op-builder "$TMP/core/mlir.cc" "-- -std=c++20" \
  "20:3 21:3 22:3 23:3 24:12 26:3 28:3 29:3"

cat > "$TMP/core/gi.cc" <<'CORE_EOF'
extern int ext;
extern const int cext;
extern int later;
int defined = 1;
int a = ext;
int b = defined;
int c = ext + 1;
static int d = cext;
int f(int);
int e = f(ext);
int later = 2;
int g = later;
const int &h = ext;
int *i = &ext;
namespace n { extern int q; int r = q; }
struct S { static int sm; static int sm2; };
int j = S::sm;
int S::sm2 = ext;
void fn() { static int k = ext; int l = ext; }
auto lam = [] { return ext; };
extern int ext2; extern int ext2; int m = ext2 * ext;
CORE_EOF
core_case cppcoreguidelines-interfaces-global-init "$TMP/core/gi.cc" "-- -std=c++20" \
  "5:5 7:5 8:12 10:5 13:12 14:6 15:33 17:5 18:8 20:6 21:39"

cat > "$TMP/core/cap.cc" <<'CORE_EOF'
struct S {
  int m;
  void f() {
    int l = 0;
    auto a = [=] { return m; };
    auto b = [=] { return this->m; };
    auto c = [=] { return l; };
    auto d = [=, this] { return m; };
    auto e = [this] { return m; };
    auto g = [&] { return m; };
    auto h = [=] { f(); };
    auto i = [=, *this] { return m; };
    auto j = [ = ](int x) { return x + m + l; };
    auto k = [=] { return sizeof(m); };
  }
};
CORE_EOF
core_case cppcoreguidelines-misleading-capture-default-by-value "$TMP/core/cap.cc" "-- -std=c++20" \
  "5:15 6:15 8:15 11:15 12:15 13:16"

cat > "$TMP/core/pmi.cc" <<'CORE_EOF'
struct Str { Str(); Str(const char *); Str &operator=(const char *); };
int glob;
int fn();
struct A {
  int a, b, c, d, e, f, g, h;
  int *p;
  Str s;
  int i = 0;
  A(int x, int y) {
    a = x;
    b = x + y;
    c = 1;
    d = fn();
    e = glob;
    this->f = 2;
    g += 1;
    p = nullptr;
    s = "abc";
    i = 5;
    if (x) h = 1;
    h = 3;
  }
};
struct B { int a, b, c; B() : a(0) { a = 1; b = a; c = 3; } };
struct C { int a, b; int get() const; C(int v) { int t = v; a = t; b = get(); } };
struct D { int a, b; D() { glob = 1; a = 1; fn(); b = 2; } };
struct E { int x; int y; E() { y = 1; x = 2; } };
struct F { union { int u; float v; }; int z; F() { u = 1; z = 2; } };
struct G { int a[3]; int *q; int &r; G(int &x) : r(x) { a[0] = 1; q = &r; r = 2; } };
template <class T> struct H { T t; int n; H(T v) { t = v; n = 1; } };
struct I { static int s; int m; I() { s = 1; m = s; } };
CORE_EOF
core_case cppcoreguidelines-prefer-member-initializer "$TMP/core/pmi.cc" "-- -std=c++20" \
  "10:5 11:5 12:5 13:5 14:5 15:5 17:5 18:5 19:5 24:38 24:45 24:52 25:68 26:38 26:51 27:32 27:39 28:59 30:52 30:59 31:46"

cat > "$TMP/core/cont.cc" <<'CORE_EOF'
namespace std {
using size_t = unsigned long;
template <class T> struct vector { T &operator[](size_t); const T &operator[](size_t) const; T &at(size_t); const T &at(size_t) const; };
template <class T, size_t N> struct array { T &operator[](size_t); T &at(size_t); };
template <class K, class V> struct map { V &operator[](const K &); V &at(const K &); };
template <class K, class V> struct unordered_map { V &operator[](const K &); V &at(const K &); };
template <class T> struct span { T &operator[](size_t); };
template <class T> struct basic_string { T &operator[](size_t); T &at(size_t); };
using string = basic_string<char>;
}
struct Mine { int &operator[](int); int &at(int); };
struct NoAt { int &operator[](int); };
struct OtherAt { int &operator[](int); int &at(int, int); };
struct Priv { int &operator[](int); private: int &at(int); };
void f(std::vector<int> &v, const std::vector<int> &cv, std::array<int,3> &a, std::map<int,int> &m, std::unordered_map<int,int> &um, std::span<int> s, std::string &str, Mine &mine, NoAt &n, OtherAt &o, Priv &p, int *raw, std::vector<int> *pv) {
  v[0];
  cv[1];
  a[0];
  m[0];
  um[0];
  s[0];
  str[0];
  mine[0];
  n[0];
  o[0];
  p[0];
  raw[0];
  (*pv)[0];
  pv->operator[](0);
  int x[3]; x[0];
  int y = v[0] + v[1];
}
template <class T> void t(std::vector<T> &v, std::vector<int> &w) { v[0]; w[0]; }
CORE_EOF
core_case cppcoreguidelines-pro-bounds-avoid-unchecked-container-access "$TMP/core/cont.cc" "-- -std=c++20" \
  "16:4 17:5 18:4 21:4 22:6 23:7 24:4 25:4 26:4 28:8 29:3 31:12 31:19 33:76"

cat > "$TMP/core/cont3.cc" <<'CORE_EOF'
namespace std { template <class T> struct vector { T &operator[](int); T &at(int); T *begin(); T *end(); }; }
struct D { int a, b; };
void use(int);
void f(std::vector<int> v, std::vector<std::vector<int>> vv) {
  D d{v[0], v[1]};
  auto lam = [&](int i) { return v[i]; };
  use([&] { int y = v[2]; return y; }());
  for (int x : vv[0]) {}
}
CORE_EOF
core_case cppcoreguidelines-pro-bounds-avoid-unchecked-container-access "$TMP/core/cont3.cc" "-- -std=c++20" \
  "5:8 5:14 6:35 7:22 8:18"

assert_contains "llvm-include-order message" \
  "$("$BIN" '--checks=-*,llvm-include-order' "$TMP/core/c.cc"  2>&1 || true)" \
  '#includes are not sorted properly [llvm-include-order]'
assert_contains "llvm-prefer-isa-or-dyn-cast-in-conditionals message" \
  "$("$BIN" '--checks=-*,llvm-prefer-isa-or-dyn-cast-in-conditionals' "$TMP/core/isa.cc"  2>&1 || true)" \
  'cast<> in conditional will assert rather than return a null pointer [llvm-prefer-isa-or-dyn-cast-in-conditionals]'
assert_contains "llvm-prefer-isa-or-dyn-cast-in-conditionals message" \
  "$("$BIN" '--checks=-*,llvm-prefer-isa-or-dyn-cast-in-conditionals' "$TMP/core/isa.cc"  2>&1 || true)" \
  'isa_and_nonnull<> is preferred over an explicit test for null followed by calling isa<> [llvm-prefer-isa-or-dyn-cast-in-conditionals]'
assert_contains "llvm-prefer-isa-or-dyn-cast-in-conditionals message" \
  "$("$BIN" '--checks=-*,llvm-prefer-isa-or-dyn-cast-in-conditionals' "$TMP/core/isa.cc"  2>&1 || true)" \
  'return value from dyn_cast<> not used [llvm-prefer-isa-or-dyn-cast-in-conditionals]'
assert_contains "llvm-formatv-string message" \
  "$("$BIN" '--checks=-*,llvm-formatv-string' "$TMP/core/fmt.cc"  2>&1 || true)" \
  'format string requires 2 arguments, but 1 argument was provided [llvm-formatv-string]'
assert_contains "llvm-formatv-string message" \
  "$("$BIN" '--checks=-*,llvm-formatv-string' "$TMP/core/fmt.cc"  2>&1 || true)" \
  'argument unused in format string [llvm-formatv-string]'
assert_contains "llvm-formatv-string message" \
  "$("$BIN" '--checks=-*,llvm-formatv-string' "$TMP/core/fmt.cc"  2>&1 || true)" \
  'format string mixes automatic and explicit indices [llvm-formatv-string]'
assert_contains "llvm-formatv-string message" \
  "$("$BIN" '--checks=-*,llvm-formatv-string' "$TMP/core/fmt.cc"  2>&1 || true)" \
  'invalid replacement index in format string [llvm-formatv-string]'
assert_contains "llvm-type-switch-case-types message" \
  "$("$BIN" '--checks=-*,llvm-type-switch-case-types' "$TMP/core/ts2.cc"  2>&1 || true)" \
  'redundant explicit template argument [llvm-type-switch-case-types]'
assert_contains "llvm-type-switch-case-types message" \
  "$("$BIN" '--checks=-*,llvm-type-switch-case-types' "$TMP/core/ts2.cc"  2>&1 || true)" \
  'lambda parameter needlessly uses '\''auto'\'', use explicit type instead [llvm-type-switch-case-types]'
assert_contains "llvm-use-ranges message" \
  "$("$BIN" '--checks=-*,llvm-use-ranges' "$TMP/core/ranges.cc"  2>&1 || true)" \
  'use an LLVM range-based algorithm [llvm-use-ranges]'
assert_contains "llvm-use-vector-utils message" \
  "$("$BIN" '--checks=-*,llvm-use-vector-utils' "$TMP/core/vu.cc"  2>&1 || true)" \
  'use '\''map_to_vector'\'' [llvm-use-vector-utils]'
assert_contains "cppcoreguidelines-missing-std-forward message" \
  "$("$BIN" '--checks=-*,cppcoreguidelines-missing-std-forward' "$TMP/core/fwd.cc"  2>&1 || true)" \
  'forwarding reference parameter '\''x'\'' is never forwarded inside the function body [cppcoreguidelines-missing-std-forward]'
assert_contains "cppcoreguidelines-rvalue-reference-param-not-moved message" \
  "$("$BIN" '--checks=-*,cppcoreguidelines-rvalue-reference-param-not-moved' "$TMP/core/mv.cc"  2>&1 || true)" \
  'rvalue reference parameter '\''x'\'' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]'
assert_contains "portability-simd-intrinsics message" \
  "$("$BIN" '--checks=-*,portability-simd-intrinsics' "$TMP/core/simd.cc"  2>&1 || true)" \
  ''\''_mm_add_ps'\'' is a non-portable x86_64 intrinsic function [portability-simd-intrinsics]'
assert_contains "llvm-twine-local message" \
  "$("$BIN" '--checks=-*,llvm-twine-local' "$TMP/core/twine.cc" -- -std=c++20 2>&1 || true)" \
  'twine variables are prone to use-after-free bugs [llvm-twine-local]'
assert_contains "llvm-prefer-register-over-unsigned message" \
  "$("$BIN" '--checks=-*,llvm-prefer-register-over-unsigned' "$TMP/core/unsigned.cc" -- -std=c++20 2>&1 || true)" \
  'variable '\''a'\'' declared as '\''unsigned int'\''; use '\''llvm::Register'\'' instead [llvm-prefer-register-over-unsigned]'
assert_contains "llvm-prefer-static-over-anonymous-namespace message" \
  "$("$BIN" '--checks=-*,llvm-prefer-static-over-anonymous-namespace' "$TMP/core/anon.cc" -- -std=c++20 2>&1 || true)" \
  'function '\''f'\'' is declared in an anonymous namespace; prefer using '\''static'\'' for restricting visibility [llvm-prefer-static-over-anonymous-namespace]'
assert_contains "llvm-prefer-static-over-anonymous-namespace message" \
  "$("$BIN" '--checks=-*,llvm-prefer-static-over-anonymous-namespace' "$TMP/core/anon.cc" -- -std=c++20 2>&1 || true)" \
  'place static function '\''already'\'' outside of an anonymous namespace [llvm-prefer-static-over-anonymous-namespace]'
assert_contains "llvm-redundant-casting message" \
  "$("$BIN" '--checks=-*,llvm-redundant-casting' "$TMP/core/casts.cc" -- -std=c++20 2>&1 || true)" \
  'redundant use of '\''cast'\'' [llvm-redundant-casting]'
assert_contains "llvm-use-new-mlir-op-builder message" \
  "$("$BIN" '--checks=-*,llvm-use-new-mlir-op-builder' "$TMP/core/mlir.cc" -- -std=c++20 2>&1 || true)" \
  'use '\''OpType::create(builder, ...)'\'' instead of '\''builder.create<OpType>(...)'\'' [llvm-use-new-mlir-op-builder]'
assert_contains "cppcoreguidelines-interfaces-global-init message" \
  "$("$BIN" '--checks=-*,cppcoreguidelines-interfaces-global-init' "$TMP/core/gi.cc" -- -std=c++20 2>&1 || true)" \
  'initializing non-local variable with non-const expression depending on uninitialized non-local variable '\''ext'\'' [cppcoreguidelines-interfaces-global-init]'
assert_contains "cppcoreguidelines-misleading-capture-default-by-value message" \
  "$("$BIN" '--checks=-*,cppcoreguidelines-misleading-capture-default-by-value' "$TMP/core/cap.cc" -- -std=c++20 2>&1 || true)" \
  'lambdas that implicitly capture '\''this'\'' should not specify a by-value capture default [cppcoreguidelines-misleading-capture-default-by-value]'
assert_contains "cppcoreguidelines-misleading-capture-default-by-value message" \
  "$("$BIN" '--checks=-*,cppcoreguidelines-misleading-capture-default-by-value' "$TMP/core/cap.cc" -- -std=c++20 2>&1 || true)" \
  'lambdas that capture '\''this'\'' should not specify a by-value capture default [cppcoreguidelines-misleading-capture-default-by-value]'
assert_contains "cppcoreguidelines-prefer-member-initializer message" \
  "$("$BIN" '--checks=-*,cppcoreguidelines-prefer-member-initializer' "$TMP/core/pmi.cc" -- -std=c++20 2>&1 || true)" \
  ''\''a'\'' should be initialized in a member initializer of the constructor [cppcoreguidelines-prefer-member-initializer]'
assert_contains "cppcoreguidelines-pro-bounds-avoid-unchecked-container-access message" \
  "$("$BIN" '--checks=-*,cppcoreguidelines-pro-bounds-avoid-unchecked-container-access' "$TMP/core/cont.cc" -- -std=c++20 2>&1 || true)" \
  'possibly unsafe '\''operator[]'\'', consider bounds-safe alternatives [cppcoreguidelines-pro-bounds-avoid-unchecked-container-access]'

mkdir -p "$TMP/core/llvm/include/llvm/ADT"
printf 'int x;\n' > "$TMP/core/llvm/include/llvm/ADT/no.h"
printf '#ifndef WRONG_H\n#define WRONG_H\n#endif // FOO\n' > "$TMP/core/llvm/include/llvm/ADT/wrong.h"
printf '#ifndef LLVM_ADT_GOOD_H\n#define LLVM_ADT_GOOD_H\n#endif // LLVM_ADT_GOOD_H\n' > "$TMP/core/llvm/include/llvm/ADT/good.h"
core_case llvm-header-guard "$TMP/core/llvm/include/llvm/ADT/no.h" "" "1:1"
core_case llvm-header-guard "$TMP/core/llvm/include/llvm/ADT/wrong.h" "" "1:9 3:2"
core_case llvm-header-guard "$TMP/core/llvm/include/llvm/ADT/good.h" "" ""

# Union members: anonymous aggregates count through `->` too, named unions only through `.`.
cat > "$TMP/union_access.cpp" <<'UEOF'
union U { int i; float f; };
struct S { union { int a; float b; }; int k; };
struct Anon { union { int q; struct { int lo, hi; }; }; int f() { return q + this->hi; } };
int g(U u, U *p, S *s, Anon *a) { return u.i + p->i + (*p).i + s->a + s->k + a->lo; }
UEOF
out=$("$BIN" --semantic --checks='-*,cppcoreguidelines-pro-type-union-access' "$TMP/union_access.cpp" -- -std=c++17)
for at in 3:74 3:84 4:44 4:60 4:67 4:81; do
  assert_contains "union access $at" "$out" "union_access.cpp:$at:"
done
assert_eq "union access count" "6" "$(grep -c 'union-access' <<<"$out")"

# Members defined outside their class but inside an anonymous namespace.
mkdir -p "$TMP/anonmem"
cat > "$TMP/anonmem/p.cpp" <<'EOF'
namespace {
class R {
 public:
  R(); ~R();
  int run(int);
  int inl() { return 1; }
  R &operator=(const R &);
  operator int() const;
  static void s();
  template <class T> void t(T);
};
R::R() {}
R::~R() {}
int R::run(int x) { return x; }
R &R::operator=(const R &) { return *this; }
R::operator int() const { return 0; }
void R::s() {}
template <class T> void R::t(T) {}
struct O { struct I { void m(); }; };
void O::I::m() {}
template <class T> struct C { void f(); };
template <class T> void C<T>::f() {}
int free_fn() { return 0; }
}
namespace x { struct S { void m(); }; namespace { void S_free(); } void S::m() {} }
struct G { void m(); };
void G::m() {}
EOF
echo "=== members inside anonymous namespaces ==="
out="$("$BIN" --checks='-*,llvm-prefer-static-over-anonymous-namespace' "$TMP/anonmem/p.cpp" -- -std=c++17 |
  sed -n 's#^.*/p.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "members inside anonymous namespaces" "$out" '12:4 13:4 14:8 15:7 16:4 17:9 18:28 20:12 22:31 23:5 '

# A `static` that a macro wrote exempts the function.
cp /dev/null "$TMP/anonmem/q.cpp"
printf '#define FN(n) static int n()\n#define ST static\nnamespace {\nstatic int a() { return 0; }\nFN(b) { return 0; }\nST int c() { return 0; }\nint d() { return 0; }\nstatic void e();\n}\n' > "$TMP/anonmem/q.cpp"
echo "=== macro static inside anonymous namespaces ==="
out="$("$BIN" --checks='-*,llvm-prefer-static-over-anonymous-namespace' "$TMP/anonmem/q.cpp" -- -std=c++17 |
  sed -n 's#^.*/q.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "macro static inside anonymous namespaces" "$out" '4:12 7:5 '

# A declaration that a macro starts is passed over; a name in its argument is not.
printf '#define FN(n) int n()\n#define T int\n#define ARG(n) n\nnamespace {\nFN(b) { return 0; }\nT c() { return 0; }\nint ARG(d)() { return 0; }\n}\n' > "$TMP/anonmem/r.cpp"
echo "=== macros starting declarations inside anonymous namespaces ==="
out="$("$BIN" --checks='-*,llvm-prefer-static-over-anonymous-namespace' "$TMP/anonmem/r.cpp" -- -std=c++17 |
  sed -n 's#^.*/r.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | tr '\n' ' ')"
assert_eq "macro-started declarations" "$out" '7:9 '

# Tuple-like bindings, later declarators and member templates.
mkdir -p "$TMP/idlen"
cat > "$TMP/idlen/s.cpp" <<'EOF'
#include <map>
#include <string>
#include <utility>
struct P { int first_; int second_; };
void f(std::map<int, int> m, P p) {
  const auto [base, k0] = p;
  for (const auto& [e, st] : m) {}
  for (auto [hs, le] : m) {}
  auto [it, first] = m.emplace(1, 2);
}
namespace n { constexpr int AT = 2, A2 = 7, ENV = 16; }
struct S {
  template <class F> void edge(int s, F fit) { int v = s; }
  static int eval(const int &in, const int &get) { return in; }
};
template <class T> void g(T t) { T v; auto it = t; }
EOF
echo "=== identifier length of bindings and later declarators ==="
out="$("$BIN" --checks='-*,readability-identifier-length' "$TMP/idlen/s.cpp" -- -std=c++17 |
  sed -n 's#^.*/s.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -u -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "identifier length" "$out" '5:27 5:32 7:21 7:24 8:14 8:18 9:9 11:29 11:37 13:36 13:52 14:30 16:29 16:36 16:44 '

# Neither check of clang-tidy 23 sees an array through a reference, the index in
# a lambda, or a union through a typedef's name.
{
  cat >"$TMP/bounds.cpp" <<'X'
typedef union W { long i; double d; } W;
union U { int a; float f; };
struct S { int (&m)[3]; int o[3]; };
int g[3];
int (&gr)[3] = g;
void f(int (&r)[3], int i, S &s, W w, U u) {
  r[i] = 0;
  s.m[i] = 0;
  s.o[i] = 0;
  gr[i] = 0;
  g[i] = 0;
  w.i = 1;
  u.a = 1;
  [&] { g[i] = 0; };
}
X
  out=$("$BIN" --semantic --checks='-*,cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-type-union-access' \
    "$TMP/bounds.cpp" -- -std=c++17 2>&1 | grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "array through a reference or in a lambda, union through a typedef" "$out" "9:3 11:3 13:5 "
}

# A static member through an object, data too; not what a template may mean.
{
  cat >"$TMP/static.cpp" <<'X'
struct S { static int v; static void f(); int m; };
void g(S s, S *p) {
  s.v = 1;
  s.f();
  p->f();
  (void)p->v;
  s.m = 1;
  (void)S::v;
}
template <class T> struct W : S { void a(T *q) { q->next->step(1); q->e.T::eval(); } };
X
  out=$("$BIN" --semantic --checks='-*,readability-static-accessed-through-instance' "$TMP/static.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "static members through an instance" "$out" "3:3 4:3 5:3 6:9 "
}

# static calls through an instance are placed at the object.
{
  cat >"$TMP/statobj.cpp" <<'X'
struct L { static void fail(int); static int v; };
L *get();
void f(L lx, L *p, L a[3]) {
  lx.fail(1);
  if (p) p->fail(2);
  (*p).fail(3);
  a[1].fail(4);
  get()->fail(5);
  (lx).v = 1;
  int n = (*p).v + a[2].v;
}
X
  out=$("$BIN" --semantic --checks='-*,readability-static-accessed-through-instance' "$TMP/statobj.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "static calls through an instance are placed at the object" "$out" "4:3 5:10 6:3 7:3 8:3 9:3 10:11 10:20 "
}

# A reference, or a member named without this->, is still placed at the object.
{
  cat >"$TMP/statref.cpp" <<'X'
struct L { void fail(int); static void fail(int, int); };
struct P { L lx; L &r;
 void g(int i) {
  lx.fail(i, i);
  r.fail(i, i);
  this->lx.fail(1, 2);
 } };
X
  out=$("$BIN" --semantic --checks='-*,readability-static-accessed-through-instance' "$TMP/statref.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "static calls through a reference or an implicit member" "$out" "4:3 5:3 6:3 "
}

# A typedef name hides a union from the rule; an anonymous member is none.
{
  cat >"$TMP/unions.cpp" <<'X'
#include <vector>
typedef union W { int i; float f; } W;
union V { int i; float f; };
typedef V Vt;
struct C { union { int n; char *p; }; int t; };
typedef C Ct;
int a(W &w, V &v, Vt &x, Ct &c, std::vector<C> &cs, std::vector<V> &vs) {
  int r = w.i;
  r += v.i;
  r += x.i;
  r += c.n;
  r += cs[0].n;
  r += vs[0].i;
  return r;
}
X
  out=$("$BIN" --semantic --checks='-*,cppcoreguidelines-pro-type-union-access' "$TMP/unions.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "union access through typedefs" "$out" "9:10 11:10 12:14 "
}
