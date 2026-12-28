# flow: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# The expected lines are clang-tidy 23's for the same fixtures; the ones edg-tidy
# knowingly misses are left out and named at their case.

mkdir -p "$TMP/flow"

# flow_case label check file args...: the warnings of one file, without its directory.
flow_case() {
  local label="$1" check="$2" file="$3"; shift 3
  local got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$check" "$TMP/flow/$file" -- "$@" | sed -n 's#^.*/##; /: warning: /p' |
    grep "^$file:" | LC_ALL=C sort -t: -k2n -k3n)" || true
  assert_eq "flow $label" "$got" "$want"
}

cat > "$TMP/flow/opt.h" <<'EOF'
namespace std {
struct nullopt_t { explicit constexpr nullopt_t(int) {} }; inline constexpr nullopt_t nullopt{0};
struct in_place_t {}; inline constexpr in_place_t in_place{};
template <class T> struct optional {
  constexpr optional() noexcept; constexpr optional(nullopt_t) noexcept;
  optional(const optional &); optional(optional &&);
  template <class U = T> constexpr optional(U &&);
  template <class... A> constexpr explicit optional(in_place_t, A &&...);
  optional &operator=(nullopt_t) noexcept; optional &operator=(const optional &); optional &operator=(optional &&);
  template <class U = T> optional &operator=(U &&);
  const T &operator*() const &; T &operator*() &; T &&operator*() &&;
  const T *operator->() const; T *operator->();
  const T &value() const &; T &value() &; T &&value() &&;
  template <class U> T value_or(U &&) const;
  constexpr explicit operator bool() const noexcept; constexpr bool has_value() const noexcept;
  void reset() noexcept; template <class... A> T &emplace(A &&...); void swap(optional &) noexcept;
};
template <class T> optional<T> make_optional(T &&);
template <class T, class U> bool operator==(const optional<T> &, const optional<U> &);
template <class T, class U> bool operator!=(const optional<T> &, const optional<U> &);
template <class T> bool operator==(const optional<T> &, nullopt_t);
template <class T> bool operator!=(const optional<T> &, nullopt_t);
template <class T> bool operator==(nullopt_t, const optional<T> &);
template <class T> bool operator!=(nullopt_t, const optional<T> &);
template <class T, class U> bool operator==(const optional<T> &, const U &);
template <class T, class U> bool operator!=(const optional<T> &, const U &);
template <class T> struct remove_reference { typedef T type; }; template <class T> struct remove_reference<T&> { typedef T type; }; template <class T> struct remove_reference<T&&> { typedef T type; };
template <class T> typename remove_reference<T>::type &&move(T &&t) noexcept;
template <class T> void swap(T &, T &);
}
EOF

cat > "$TMP/flow/opt.cpp" <<'EOF'
#include "opt.h"
void assert_fail() __attribute__((noreturn));
#define assert(x) ((x) ? (void)0 : assert_fail())
typedef std::optional<int> O;
O get(); void use(int); void mut(O &); void cmut(const O &); void pmut(O *); void unknown(); bool cond();
[[noreturn]] void die();
struct S { int a; void m(); };
struct H { O o; O p; const O &ref() const; O val() const; void touch(); void look() const; O &mref(); H *next; };
void f01(O o) { use(*o); }
void f02(O o) { if (o) use(*o); }
void f03(O o) { if (o.has_value()) use(o.value()); }
void f04(O o) { if (!o) return; use(*o); }
void f05(O o) { if (!o.has_value()) { die(); } use(*o); }
void f06(O o) { if (o == std::nullopt) return; use(*o); }
void f07(O o) { if (o != std::nullopt) use(*o); }
void f08(O o) { if (o == 5) use(*o); }
void f09(O o) { if (o != 5) use(*o); }
void f10(O o) { if (o && *o > 1) use(*o); }
void f11(O o) { if (!o || *o > 1) return; use(*o); }
void f12(O o) { use(o ? *o : 0); }
void f13(O o) { use(o.has_value() ? o.value() : 0); }
void f14(O o) { bool b = o.has_value(); if (b) use(*o); }
void f15(O o) { bool b = !o; if (!b) use(*o); }
void f16(O o, bool x) { if (x) o = 1; if (x) use(*o); }
void f17(O o, bool x) { if (x) o = 1; use(*o); }
void f18(O o) { o = 1; use(*o); }
void f19(O o) { o.emplace(1); use(*o); }
void f20(O o) { o = std::make_optional(1); use(*o); }
void f21(O o) { if (o) { o.reset(); use(*o); } }
void f22(O o) { if (o) { o = std::nullopt; use(*o); } }
void f23(O o) { if (o) { o = get(); use(*o); } }
void f24(O o) { if (o) { mut(o); use(*o); } }
void f25(O o) { if (o) { cmut(o); use(*o); } }
void f26(O o) { if (o) { unknown(); use(*o); } }
void f27(O o) { if (o) { pmut(&o); use(*o); } }
void f28() { O o; use(*o); }
void f29() { O o = 1; use(*o); }
void f30() { O o = get(); use(*o); }
void f31() { O o = get(); if (o) use(*o); }
void f32() { use(*get()); }
void f33() { if (get()) use(*get()); }
void f34(H h) { if (h.o) use(*h.o); }
void f35(H h) { if (h.o) use(*h.p); }
void f36(H h) { if (h.o) { h.touch(); use(*h.o); } }
void f37(H h) { if (h.o) { h.look(); use(*h.o); } }
void f38(H h) { if (h.o) { unknown(); use(*h.o); } }
void f39(H &h) { if (h.ref()) use(*h.ref()); }
void f40(H &h) { if (h.val()) use(*h.val()); }
void f41(H *h) { if (h->o) use(*h->o); }
void f42(H *h) { if (h->next->o) use(*h->next->o); }
void f43(O o) { while (!o) o = get(); use(*o); }
void f44(O o) { for (; o; o = get()) use(*o); }
void f45(O o) { while (cond()) { if (!o) continue; use(*o); } }
void f46(O o) { if (!o) { o = 1; } use(*o); }
void f47(O o) { do { o = get(); } while (!o.has_value()); use(*o); }
void f48(O o) { switch (cond()) { case 1: use(*o); break; } }
void f49(O o) { if (!o) return; switch (cond()) { case 1: use(*o); break; default: break; } }
void f50(O o, O q) { if (o) { o.swap(q); use(*o); } }
void f51(O o, O q) { if (o) { std::swap(o, q); use(*o); } }
void f52(O o) { if (o) { O q = std::move(o); use(*q); use(*o); } }
void f53(O o) { O q = o; if (q) use(*o); }
void f54(O o) { if (o) { O q = o; use(*q); } }
void f55(O o) { if (o.has_value() == true) use(*o); }
void f56(O o) { if (false == o.has_value()) return; use(*o); }
void f57(O o) { use(o.value_or(0)); if (o.value_or(0) != 0) use(*o); }
void f58(std::optional<S> o) { o->m(); if (o) o->m(); }
void f59(O o, O q) { if (o && q) use(*o + *q); if (o || q) use(*o); }
void f60(O o, O q) { if (o == q && o) use(*q); }
void f61(O o) { auto l = [&] { use(*o); }; if (o) l(); }
void f62(O o) { if (o) { auto l = [o] { use(*o); }; l(); } }
void f63(O o) { int *p = 0; if (o) p = &*o; use(*o); }
void f64(O &o) { if (o) use(*o); use(*o); }
void f65(O o) { if (!o) { goto out; } use(*o); out: return; }
void f66(O o) { try { use(*o); } catch (...) { use(*o); } }
void f67(O o) { if (cond() && o) use(*o); if (o && cond()) use(*o); if (o || cond()) use(*o); }
void f68(O o) { assert(o); use(*o); }
void f69(O o) { if (o) {} use(*o); }
void f70(const H &h) { if (!h.o.has_value()) return; use(h.o.value()); }
struct C { O m; void chk() { if (m) use(*m); } void bad() { use(*m); } void inv() { if (m) { unknown(); use(*m); } } void inv2() { if (m) { bad(); use(*m); } } void k() const { if (m) { bad2(); use(*m); } } void bad2() const; };
template <class T> void t(std::optional<T> o) { use(*o); }
void ti() { t<int>(1); }
void f71(std::optional<O> oo) { if (oo && *oo) use(**oo); if (oo) use(**oo); }
void f72(O o) { O &r = o; if (r) use(*o); }
void f73(O o) { if (o) { O &r = o; r.reset(); use(*o); } }
void f74(O o) { if (!o) throw 1; use(*o); }
void f75(O o) { while (true) { if (o) break; o = get(); } use(*o); }
void f76(O o, bool x) { if (!o && x) return; use(*o); }
void f77(O o, bool x) { if (x && !o) return; if (x) use(*o); }
EOF

cat > "$TMP/flow/opt2.cpp" <<'EOF'
#include "opt.h"
typedef std::optional<int> O;
O get(); void use(int); void mut(O &); void unknown(); bool cond(); const O &getref(); O &getmref(); bool isSet(const O &);
struct V { O operator[](int) const; O &operator[](int); O *begin(); O *end(); };
struct B { O o; bool has; const B &child() const; const O &opt(int i) const; bool ok() const; void init(); static O s(); };
extern O g;
void g01(int x) { O o; if (x > 0) o = 1; if (x > 0) use(*o); }
void g02() { if (auto o = get()) use(*o); }
void g03() { if (auto o = get(); o) use(*o); }
bool g04(O o) { return o && *o > 0; }
bool g05(O o) { bool ok = o && *o > 0; return ok; }
void g06(O o) { *std::move(o); }
void g07(O o) { std::move(o).value(); }
void g08(V v) { if (v[0]) use(*v[0]); }
void g09(V v) { use(*v[0]); }
void g10(const V v) { if (v[0]) use(*v[0]); }
void g11(V v) { for (O &o : v) { use(*o); } }
void g12(V v) { for (O &o : v) { if (!o) continue; use(*o); } }
void g13(B b) { if (b.child().o) use(*b.child().o); }
void g14(B b) { if (b.opt(1)) use(*b.opt(1)); }
void g15() { if (getref()) use(*getref()); }
void g16() { if (getmref()) use(*getmref()); }
void g17() { if (B::s()) use(*B::s()); }
void g18(O o) { if (isSet(o)) use(*o); }
void g19() { if (g) { unknown(); use(*g); } }
void g20() { if (!g) g = 1; use(*g); }
void g21(B b) { if (b.has) { use(*b.o); } }
void g22(B *p) { if (!p->o) return; p->init(); use(*p->o); }
void g23(B &b) { if (!b.o) return; B c = b; use(*c.o); }
void g24(B b) { b.o = 1; use(*b.o); b = B(); use(*b.o); }
void g25() { B b; use(*b.o); }
void g26(B *p, B *q) { if (p->o) { p = q; use(*p->o); } }
void g27() { O *p = nullptr; O o; if (o) p = &o; if (p) use(**p); }
void g28(O *p) { use(**p); }
void g29(O *p) { if (*p) use(**p); }
void g30(O o) { O *p = &o; if (o) use(**p); }
void g31(O o, O q) { if (!o.has_value() || !q.has_value()) return; use(*o + *q); }
void g32(O o) { o = o ? *o : 1; use(*o); }
void g33(O o) { o = {}; use(*o); }
void g34(O o) { o = O(); use(*o); }
void g35(O o) { o = O(1); use(*o); }
void g36() { O o{}; use(*o); }
void g37() { O o{1}; use(*o); }
void g38() { O o(std::nullopt); use(*o); }
void g39() { auto o = std::make_optional(1); use(*o); }
void g40(O o, int n) { for (int i = 0; i < n; ++i) { if (i == 0) o = 1; use(*o); } }
void g41(O o) { if (!o) o.emplace(1); use(*o); }
void g42(O o) { o.has_value() ? use(*o) : void(); o.has_value() || (o = 1, true); use(*o); }
void g43(O o) { O q; q = o; if (o) use(*q); }
void g44(O o) { bool a = cond(); if (a && !o) return; if (!a) return; use(*o); }
void g45(O o) { int n = o ? 1 : 0; if (n) use(*o); }
void g46(O o) { while (o) { use(*o); o.reset(); } use(*o); }
void g47(O o) { if (!o) { while (true) {} } use(*o); }
EOF

cat > "$TMP/flow/opt3.cpp" <<'EOF'
#include "opt.h"
typedef std::optional<int> O;
void assert_fail() __attribute__((noreturn));
struct Fatal { Fatal(); __attribute__((noreturn)) ~Fatal(); Fatal &operator<<(const char *); };
#define CHECK(x) if (!(x)) Fatal() << "bad"
#define DCHECK(x) do { if (!(x)) { assert_fail(); } } while (false)
#define ASSERT_TRUE(x) switch (0) case 0: default: if (x) ; else return
O get(); void use(int); void mut(O &); void mutp(O *); void unknown(); bool cond(); int num();
struct P { O x; O y; };
struct H { O o; P p; std::optional<P> q; bool valid() const; const P &pp() const; H *self(); };
P mk(); H gh;
void h01(O o) { CHECK(o.has_value()); use(*o); }
void h02(O o) { DCHECK(o); use(*o); }
void h03(O o) { ASSERT_TRUE(o.has_value()); use(*o); }
void h04(P p) { if (!p.x || !p.y) return; use(*p.x + *p.y); }
void h05(H h) { if (!h.p.x) return; use(*h.p.x); }
void h06(H h) { if (h.q && h.q->x) use(*h.q->x); }
void h07(H h) { if (h.q.has_value() && (*h.q).x.has_value()) use(h.q.value().x.value()); }
void h08(H h) { if (h.pp().x) use(*h.pp().x); }
void h09() { if (gh.o) use(*gh.o); }
void h10() { static O so; if (!so) so = 3; use(*so); }
void h11(O o) { while (!o.has_value()) { if (cond()) return; o = get(); } use(*o); }
void h12(O o) { for (int i = 0; i < 10 && !o; ++i) { o = get(); } if (o) use(*o); }
void h13(O o) { int n = num(); if (!o) { if (n) return; o = n; } use(*o); }
void h14(O o) { switch (num()) { case 0: o = 1; break; case 1: o = 2; break; default: return; } use(*o); }
void h15(O o) { switch (num()) { case 0: case 1: o = 1; break; default: o = 2; } use(*o); }
void h16(O o) { if (cond()) o = 1; else if (cond()) o = 2; else return; use(*o); }
void h17(O o, O q) { if (!o && !q) return; if (o) use(*o); else use(*q); }
void h18(O o, O q) { O r = o ? o : q; if (r) use(*r); }
void h19(O o) { if (!o) { o.emplace(2); } use(*o); }
void h20(O o) { const bool ok = o && *o > 2; if (!ok) return; use(*o); }
void h21(O o) { bool a = o.has_value(); bool b = a; if (b) use(*o); }
void h22(O o) { if (o.has_value() != false) use(*o); if (!o.has_value() == false) use(*o); }
void h23(O o, bool f) { if (f && !o) return; if (!f) return; use(*o); }
void h24(O o) { if (!o) { throw 1; } use(*o); }
void h25(O o) { if (!o) { while (cond()) {} return; } use(*o); }
void h26(H *h) { if (!h || !h->o) return; use(*h->o); }
void h27(H &h) { if (h.valid() && h.o) use(*h.o); }
void h28(H h) { if (!h.o) return; H *s = h.self(); use(*h.o); }
void h29(H h) { auto &p = h.p; if (p.x) use(*p.x); }
void h30(H h) { const auto &x = h.p.x; if (!x) return; use(*x); use(*h.p.x); }
void h31(H h) { P p = h.p; if (p.x) use(*p.x); }
void h32(H h) { if (h.p.x) { P p = h.p; use(*p.x); } }
void h33() { P p = mk(); if (p.x) use(*p.x); }
void h34() { auto p = mk(); if (!p.x) return; use(*p.x); }
void h35(O o) { if (o) { O copy = std::move(o); use(*copy); } }
void h36(O o) { if (o == std::nullopt || o != 3) { return; } use(*o); }
void h37(O o) { if (std::nullopt == o) return; use(*o); }
void h38(O o) { if (!(o != std::nullopt)) return; use(*o); }
void h39(O o) { mutp(&o); if (o) use(*o); }
void h40(O o) { if (!o) return; for (int i = 0; i < 3; ++i) { use(*o); unknown(); } }
void h41(O o) { if (!o) return; do { use(*o); } while (cond()); }
void h42(O o) { bool done = false; while (!done) { o = get(); if (o) done = true; } use(*o); }
void h43(O o) { bool have = false; if (cond()) { o = 1; have = true; } if (have) use(*o); }
void h44(O o) { if (o) { if (cond()) o.reset(); if (o) use(*o); } }
void h45(O o) { try { if (!o) return; use(*o); } catch (...) {} }
void h46(O o) { if (!o) return; try { unknown(); } catch (...) { return; } use(*o); }
void h47(std::optional<P> p) { if (!p) return; if (!p->x) return; use(*p->x); }
void h48(std::optional<P> p) { if (p && p->x && p->y) use(*p->x + *p->y); }
void h49(O o) { O *p = &o; if (*p) use(**p); }
void h50(O o) { auto lam = [&] { o = 1; }; lam(); use(*o); }
void h51(O o) { auto lam = [](O q) { if (q) use(*q); }; lam(o); }
void h52(O o) { if (int(o.has_value())) use(*o); }
void h53(O o) { if (static_cast<bool>(o)) use(*o); }
void h54(O o) { if (bool(o)) use(*o); }
void h55(O o) { if (!!o) use(*o); }
void h56(O o) { if (o.has_value() & cond()) use(*o); }
void h57(O o) { int v = o.has_value() ? *o : -1; use(v); }
void h58(O o) { o.has_value() && (use(*o), true); }
void h59(O o) { if (auto x = o; x) use(*x); }
void h60(O o) { if (O x = o) use(*x); }
template <class T> void h61(std::optional<T> o) { if constexpr (sizeof(T) > 1) { if (o) use(*o); } }
void h62(O o) { h61<int>(o); }
struct M { O a; O b; void f() { if (!a) return; use(*a); } void g() { if (a.has_value()) { this->h(); use(*a); } } void h() const {} void i() { if (!a) a = 1; use(*a); } void j() { if (!a) { return; } b = a; use(*b); } void k() { a = 1; use(*a); b.emplace(1); use(*b); } };
void h63(H h) { if (!h.q) h.q = P(); use(h.q->x.has_value()); }
void h64(O o) { if (o.value_or(-1) < 0) return; use(*o); }
void h65(O o) { if (!o) goto end; use(*o); end:; }
EOF

cat > "$TMP/flow/st.h" <<'EOF'
namespace absl {
enum class StatusCode { kOk, kCancelled, kNotFound };
struct Status { bool ok() const; StatusCode code() const; void IgnoreError() const; Status(); Status(const Status &); Status &operator=(const Status &); void Update(const Status &); };
bool operator==(const Status &, const Status &); bool operator!=(const Status &, const Status &);
Status OkStatus(); Status CancelledError(); bool IsNotFound(const Status &);
template <class T> struct StatusOr {
  StatusOr(); StatusOr(const T &); StatusOr(const Status &); StatusOr(const StatusOr &); StatusOr(StatusOr &&);
  StatusOr &operator=(const StatusOr &); StatusOr &operator=(StatusOr &&);
  template <class U> StatusOr &operator=(U &&);
  bool ok() const; const Status &status() const &; Status status() &&;
  const T &operator*() const &; T &operator*() &; T &&operator*() &&;
  const T *operator->() const; T *operator->();
  const T &value() const &; T &value() &; T &&value() &&;
  const T &ValueOrDie() const &; template <class U> T value_or(U &&) const;
  template <class... A> T &emplace(A &&...);
};
}
EOF

cat > "$TMP/flow/st.cpp" <<'EOF'
#include "st.h"
typedef absl::StatusOr<int> O;
O get(); void use(int); void mut(O &); void unknown(); bool cond();
struct H { O o; const O &ref() const; void touch(); };
void s01(O o) { use(*o); }
void s02(O o) { if (o.ok()) use(*o); }
void s03(O o) { if (o.status().ok()) use(o.value()); }
void s04(O o) { if (!o.ok()) return; use(o.ValueOrDie()); }
void s05(O o) { if (!o.status().ok()) return; use(*o); }
void s06(O o) { absl::Status s = o.status(); if (s.ok()) use(*o); }
void s07(O o) { if (o.status() == absl::OkStatus()) use(*o); }
void s08(O o) { if (o.status() != absl::OkStatus()) return; use(*o); }
void s09(O o) { if (o.status().code() == absl::StatusCode::kOk) use(*o); }
void s10(O o) { if (o.status().code() != absl::StatusCode::kOk) return; use(*o); }
void s11(O o) { o = 1; use(*o); }
void s12(O o) { o = absl::CancelledError(); use(*o); }
void s13(O o) { if (o.ok()) { o = get(); use(*o); } }
void s14(O o) { if (o.ok()) { mut(o); use(*o); } }
void s15() { O o; use(*o); }
void s16() { O o = 1; use(*o); }
void s17() { O o = get(); use(*o); }
void s18() { use(*get()); }
void s19(H h) { if (h.o.ok()) { h.touch(); use(*h.o); } }
void s20(H &h) { if (h.ref().ok()) use(*h.ref()); }
void s21(O o) { if (absl::IsNotFound(o.status())) return; use(*o); }
void s22(O o, O p) { if (o.status() == p.status() && o.ok()) use(*p); }
void s23(O o) { absl::Status s = o.status(); if (!s.ok()) return; use(*o); }
void s24(O o) { bool b = o.ok(); if (b) use(*o); }
void s25(O o) { if (o.status() == absl::CancelledError()) use(*o); }
void s26(O o) { o.emplace(1); use(*o); }
void s27(O o) { if (o.status().code() == absl::StatusCode::kCancelled) return; use(*o); }
void s28(O o) { O q = o; if (q.ok()) use(*o); }
void s29(O o) { if (o.value_or(0)) use(*o); }
void s30(O o) { if (o.ok()) use(*o); use(*o); }
void s31(O o) { auto &&s = o.status(); if (s.ok()) use(*o); }
void s32(O o) { if (!o.ok()) { use(o.status().ok()); } use(*o); }
void s33(O o) { absl::Status s; s = o.status(); if (s.ok()) use(*o); }
void s34(O o) { if (absl::OkStatus() == o.status()) use(*o); }
void s35(O o) { absl::Status s = o.status(); s.Update(absl::CancelledError()); if (s.ok()) use(*o); }
EOF

cat > "$TMP/flow/own.cpp" <<'EOF'
namespace gsl { template <class T> using owner = T; }
using gsl::owner;
struct FILE; typedef unsigned long size_t;
extern "C" { void free(void *); void *malloc(size_t); FILE *fopen(const char *, const char *); FILE *tmpfile(); int fclose(FILE *); void *realloc(void *, size_t); void *calloc(size_t, size_t); void *aligned_alloc(size_t, size_t); FILE *freopen(const char *, const char *, FILE *); }
void consume(owner<int *>); void plain(int *); owner<int *> make(); int *get();
struct S { owner<int *> m; int *p; };
struct T { owner<int *> m; ~T() { delete m; } };
struct U { owner<int *> m = nullptr; ~U() {} };
struct V { gsl::owner<int *> a[3]; };
class Base { public: virtual ~Base(); }; class Der : public Base {};
void f(int *a, owner<int *> b) {
  int *p = new int;
  p = new int;
  owner<int *> q = new int;
  owner<int *> r = a;
  owner<int *> s = q;
  q = a;
  q = nullptr;
  q = 0;
  delete a;
  delete p;
  delete q;
  delete b;
  consume(a);
  consume(q);
  consume(new int);
  consume(nullptr);
  consume(make());
  plain(q);
  int *t = make();
  t = make();
  t = q;
  owner<int *> u = get();
  owner<int *> v = make();
  delete make();
  delete get();
}
int *g() { return new int; }
int *g2(owner<int *> o) { return o; }
owner<int *> g3(int *a) { return a; }
owner<int *> g4() { return new int; }
auto g5() { return new int; }
void h(FILE *f) {
  int *m = (int *)malloc(4);
  free(m);
  owner<int *> n = (int *)malloc(4);
  owner<FILE *> x = fopen("a", "r");
  FILE *y = fopen("a", "r");
  fclose(y);
  fclose(x);
  free(f);
  void *z = realloc(n, 8);
  FILE *w = tmpfile();
  w = freopen("a", "r", f);
}
void i() { Base *b = new Der; owner<Base *> c = new Der; delete b; delete c; int *arr = new int[3]; delete[] arr; auto *au = new int; }
template <class T> struct Holder { T *ptr; owner<T *> o; void reset() { delete ptr; delete o; } };
void j() { Holder<int> h; h.reset(); S s{new int, new int}; s.m = new int; s.p = new int; S s2 = {nullptr, nullptr}; }
void k() { int x; owner<int *> a = &x; int *arr[1] = {new int}; owner<int *> b[2] = {new int, nullptr}; static int *sp = new int; int &ref = *new int; }
int *gp = new int; owner<int *> go = new int; int *gp2 = static_cast<int *>(malloc(4));
void l(owner<int *> o, bool c) { int *p = c ? new int : nullptr; owner<int *> q = c ? o : nullptr; consume(c ? o : new int); int *r{new int}; auto lam = [] { return new int; }; }
struct W { int *p; W() : p(new int) {} }; struct W2 { owner<int *> p; W2() : p(new int) {} W2(int *a) : p(a) {} ~W2(); }; struct W3 { int *p = new int; };
EOF

cat > "$TMP/flow/own2.cpp" <<'EOF'
namespace gsl { template <class T> using owner = T; }
class Base { public: virtual ~Base(); }; class Der : public Base {};
void f() {
  Base *a = new Der;
  Base *b = new Base;
  int *c{new int};
  int *d(new int);
  Base *e; e = new Der;
  const int *g = new int;
  void *h = new int;
  auto *i = new Der;
  auto j = new Der;
  Base *k = (Base *)new Der;
  int *l = (new int);
}
Base *r() { return new Der; }
EOF

cat > "$TMP/flow/own3.cpp" <<'EOF'
namespace gsl { template <class T> using owner = T; }
typedef unsigned long size_t; extern "C" void *malloc(size_t);
struct B {}; struct D : B {}; struct S { S(int *); void m(int *); void v(void *); };
typedef int *pointer;
void plain(int *); void pv(void *); void pb(B *); void pref(int *const &); void def(pointer); gsl::owner<int *> make();
template <class T> void tp(T);
void var(int, ...);
void f(S s) {
  plain(new int);
  plain((int *)malloc(4));
  pv(malloc(4));
  pv(new int);
  pb(new B);
  pb(new D);
  pref(new int);
  def(new int);
  plain(make());
  tp(new int);
  var(1, new int);
  S t(new int);
  S *u = new S(new int);
  s.m(new int);
  s.v(malloc(1));
}
EOF

cat > "$TMP/flow/omp.cpp" <<'EOF'
struct E {}; struct D : E {};
void thr() { throw 1; }
void ext();
void nx() noexcept { throw 1; }
void a() {
#pragma omp parallel
  { throw 1; }
#pragma omp parallel
  thr();
#pragma omp parallel
  { ext(); nx(); }
#pragma omp parallel
  { try { throw D(); } catch (E &) {} try { throw 1; } catch (...) {} }
#pragma omp parallel
  { try { throw 1; } catch (E &) {} }
#pragma omp parallel for
  for (int i = 0; i < 3; ++i) { if (i) throw i; }
#pragma omp parallel
  {
#pragma omp critical
    { throw 1; }
  }
#pragma omp barrier
#pragma omp task
  { int *p = new int; delete p; }
#pragma omp parallel num_threads(2) \
    default(none)
  { try { thr(); } catch (int) { throw; } }
#pragma omp parallel
  { auto l = [] { throw 1; }; }
  int x;
#pragma omp atomic
  x++;
}
template <class T> void t() {
#pragma omp parallel
  { throw T(); }
}
void u() { t<int>(); }
EOF

cat > "$TMP/flow/ne2.c" <<'EOF'
typedef int queue_t; typedef void (^block_t)(void);
void dispatch_async(queue_t, block_t); void dispatch_after(int, queue_t, block_t); void dispatch_sync(queue_t, block_t);
void dispatch_group_async(int, queue_t, block_t); void dispatch_barrier_async(queue_t, block_t); void dispatch_group_notify(int, queue_t, block_t); void dispatch_once(int*, block_t); void dispatch_apply(int, queue_t, block_t); void dispatch_io_read(block_t);
void use(void *);
#define NOESC __attribute__((noescape))
void f(NOESC int *p, int *q, __attribute__((__noescape__)) int *r) {
  dispatch_async(1, ^{ use(p); });
  dispatch_after(2, 1, ^{ use(p); use(r); });
  dispatch_sync(1, ^{ use(p); });
  dispatch_group_async(2, 1, ^{ use(p); });
  dispatch_barrier_async(1, ^{ use(p); });
  dispatch_group_notify(2, 1, ^{ use(p); });
  dispatch_once(q, ^{ use(p); });
  dispatch_async(1, ^{ use(q); });
  dispatch_async(1, ^{ int p = 0; use(&p); });
  dispatch_async(1, (block_t)^{ use(p); });
  dispatch_async(1, ^{ ^{ use(p); }(); });
  block_t b = ^{ use(p); }; dispatch_async(1, b);
}
void g(NOESC int *p) { dispatch_async(1, ^{ (void)sizeof(*p); }); }
EOF

cat > "$TMP/flow/k2.cl" <<'EOF'
void helper(void) { get_global_id(0); }
__kernel void a(__global int *p) { helper(); barrier(1); barrier(1); }
__kernel void b(__global int *p) { if (0) get_local_id(0); barrier(1); }
__kernel void c(__global int *p) { sizeof(get_local_id(0)); barrier(1); }
__kernel void d(__global int *p);
__kernel void e(__global int *p) { work_group_barrier(CLK_LOCAL_MEM_FENCE); }
kernel __attribute__((reqd_work_group_size(1,1,1))) void f(global int *p) { barrier(1); }
#define BAR() barrier(CLK_LOCAL_MEM_FENCE)
__kernel void g(__global int *p) { BAR(); }
EOF

cat > "$TMP/flow/br.cpp" <<'EOF'
#include <algorithm>
#include <numeric>
#include <vector>
#include <iterator>
#include <random>
void f(std::vector<int> v, std::vector<int> w, int *a, std::vector<int> *p) {
  std::sort(v.begin(), v.end());
  std::sort(v.rbegin(), v.rend());
  std::find(v.begin(), v.end(), 1);
  std::find(a, a + 3, 1);
  std::find(std::begin(v), std::end(v), 1);
  std::copy(v.begin(), v.end(), w.begin());
  std::equal(v.begin(), v.end(), w.begin());
  std::equal(v.begin(), v.end(), w.begin(), w.end());
  std::accumulate(v.begin(), v.end(), 0);
  std::iota(v.begin(), v.end(), 0);
  std::is_heap(p->begin(), p->end());
  std::reverse(v.begin(), v.end());
  std::unique(v.begin(), v.end());
  std::remove(v.begin(), v.end(), 1);
  std::rotate(v.begin(), v.begin() + 1, v.end());
  std::min_element(v.cbegin(), v.cend());
  std::includes(v.begin(), v.end(), w.begin(), w.end());
  std::partial_sum(v.begin(), v.end(), w.begin());
  std::inner_product(v.begin(), v.end(), w.begin(), 0);
  std::adjacent_difference(v.begin(), v.end(), w.begin());
  std::reduce(v.begin(), v.end());
  std::random_shuffle(v.begin(), v.end());
  std::next_permutation(v.begin(), v.end());
  std::fill(v.begin() + 1, v.end(), 1);
  std::fill(v.begin(), w.end(), 1);
  std::for_each(begin(v), end(v), [](int) {});
  std::count(v.data(), v.data() + v.size(), 1);
  std::search(v.begin(), v.end(), w.begin(), w.end());
  std::transform(v.begin(), v.end(), w.begin(), [](int x) { return x; });
  std::max_element(a, a + 1);
}
EOF

cat > "$TMP/flow/br3.cpp" <<'EOF'
#include <algorithm>
#include <map>
#include <vector>
struct S { std::vector<int> v; };
void f(std::map<int, std::vector<int>> m, std::map<int, std::vector<int>>::iterator it, S *p, S s, std::vector<int> *q) {
  std::sort(it->second.begin(), it->second.end());
  std::sort(p->v.begin(), p->v.end());
  std::sort(q->begin(), q->end());
  std::sort((*it).second.begin(), (*it).second.end());
  auto at = it;
  std::lower_bound(it->second.begin(), it->second.end(), 1, [](int, int) { return true; });
}
EOF

flow_case optional-guards bugprone-unchecked-optional-access opt.cpp -std=c++20 <<'EOF'
opt.cpp:9:22: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:17:34: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:25:44: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:29:42: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:30:49: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:31:42: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:36:24: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:38:32: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:40:19: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:41:30: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:43:31: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:44:44: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:56:48: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:58:47: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:59:53: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:66:32: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:67:65: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:71:50: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:72:39: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:74:28: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:75:91: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:77:32: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:79:66: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:79:153: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:80:54: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:82:72: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:84:52: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt.cpp:87:51: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
EOF

# Missed: line 33, a pointer set from &o.
flow_case optional-paths bugprone-unchecked-optional-access opt2.cpp -std=c++20 <<'EOF'
opt2.cpp:7:58: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:12:18: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:13:17: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:14:32: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:15:22: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:16:38: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:17:39: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:20:36: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:21:33: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:22:34: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:23:31: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:24:36: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:27:35: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:28:53: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:30:51: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:31:24: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:32:48: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:34:23: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:40:31: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:42:26: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:44:38: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:46:78: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:51:48: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt2.cpp:52:56: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
EOF

# Missed: lines 53 and 61 (a by-ref lambda capture silences the variable).
flow_case optional-idioms bugprone-unchecked-optional-access opt3.cpp -std=c++20 <<'EOF'
opt3.cpp:39:57: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt3.cpp:67:50: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
opt3.cpp:76:54: warning: unchecked access to optional value [bugprone-unchecked-optional-access]
EOF

flow_case statusor abseil-unchecked-statusor-access st.cpp -std=c++20 <<'EOF'
st.cpp:5:21: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:13:69: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:14:77: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:16:49: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:17:46: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:19:23: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:21:31: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:22:18: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:25:63: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:29:63: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:31:84: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:33:40: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:34:42: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
st.cpp:36:60: warning: unchecked access to 'absl::StatusOr' value [abseil-unchecked-statusor-access]
EOF

# Missed: line 27, nullptr passed as an owner argument.
flow_case owning cppcoreguidelines-owning-memory own.cpp -std=c++17 <<'EOF'
own.cpp:6:12: warning: member variable of type 'gsl::owner<>' requires the class 'S' to implement a destructor to release the owned resource [cppcoreguidelines-owning-memory]
own.cpp:12:3: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:13:3: warning: assigning newly created 'gsl::owner<>' to non-owner 'int *' [cppcoreguidelines-owning-memory]
own.cpp:15:3: warning: expected initialization with value of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
own.cpp:17:3: warning: expected assignment source to be of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
own.cpp:20:3: warning: deleting a pointer through a type that is not marked 'gsl::owner<>'; consider using a smart pointer instead [cppcoreguidelines-owning-memory]
own.cpp:21:3: warning: deleting a pointer through a type that is not marked 'gsl::owner<>'; consider using a smart pointer instead [cppcoreguidelines-owning-memory]
own.cpp:24:11: warning: expected argument of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
own.cpp:30:3: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:31:3: warning: assigning newly created 'gsl::owner<>' to non-owner 'int *' [cppcoreguidelines-owning-memory]
own.cpp:33:3: warning: expected initialization with value of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
own.cpp:35:3: warning: deleting a pointer through a type that is not marked 'gsl::owner<>'; consider using a smart pointer instead [cppcoreguidelines-owning-memory]
own.cpp:36:3: warning: deleting a pointer through a type that is not marked 'gsl::owner<>'; consider using a smart pointer instead [cppcoreguidelines-owning-memory]
own.cpp:38:12: warning: returning a newly created resource of type 'int *' or 'gsl::owner<>' from a function whose return type is not 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:39:27: warning: returning a newly created resource of type 'int *' or 'gsl::owner<>' from a function whose return type is not 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:42:13: warning: returning a newly created resource of type 'int *' or 'gsl::owner<>' from a function whose return type is not 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:44:3: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:45:3: warning: calling legacy resource function without passing a 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:48:3: warning: initializing non-owner 'FILE *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:49:3: warning: calling legacy resource function without passing a 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:51:3: warning: calling legacy resource function without passing a 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:52:3: warning: initializing non-owner 'void *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:53:3: warning: initializing non-owner 'FILE *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:54:3: warning: assigning newly created 'gsl::owner<>' to non-owner 'FILE *' [cppcoreguidelines-owning-memory]
own.cpp:54:7: warning: calling legacy resource function without passing a 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:56:58: warning: deleting a pointer through a type that is not marked 'gsl::owner<>'; consider using a smart pointer instead [cppcoreguidelines-owning-memory]
own.cpp:56:78: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:56:101: warning: deleting a pointer through a type that is not marked 'gsl::owner<>'; consider using a smart pointer instead [cppcoreguidelines-owning-memory]
own.cpp:56:115: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:57:44: warning: member variable of type 'gsl::owner<>' requires the class 'Holder' to implement a destructor to release the owned resource [cppcoreguidelines-owning-memory]
own.cpp:58:76: warning: assigning newly created 'gsl::owner<>' to non-owner 'int *' [cppcoreguidelines-owning-memory]
own.cpp:59:19: warning: expected initialization with value of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
own.cpp:59:105: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:60:1: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:60:47: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:61:108: warning: expected argument of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
own.cpp:61:159: warning: returning a newly created resource of type 'int *' or 'gsl::owner<>' from a lambda whose return type is not 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own.cpp:62:105: warning: expected initialization of owner member variable with value of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
EOF

flow_case owning-init cppcoreguidelines-owning-memory own2.cpp -std=c++17 <<'EOF'
own2.cpp:5:3: warning: initializing non-owner 'Base *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own2.cpp:7:3: warning: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own2.cpp:8:12: warning: assigning newly created 'gsl::owner<>' to non-owner 'Base *' [cppcoreguidelines-owning-memory]
own2.cpp:11:3: warning: initializing non-owner 'Der *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own2.cpp:12:3: warning: initializing non-owner 'Der *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own2.cpp:16:13: warning: returning a newly created resource of type 'Base *' or 'gsl::owner<>' from a function whose return type is not 'gsl::owner<>' [cppcoreguidelines-owning-memory]
EOF

flow_case owning-arguments cppcoreguidelines-owning-memory own3.cpp -std=c++17 <<'EOF'
own3.cpp:9:9: warning: initializing non-owner argument of type 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:10:16: warning: initializing non-owner argument of type 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:11:6: warning: initializing non-owner argument of type 'void *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:12:6: warning: initializing non-owner argument of type 'void *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:13:6: warning: initializing non-owner argument of type 'B *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:14:6: warning: initializing non-owner argument of type 'B *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:15:8: warning: initializing non-owner argument of type 'int *const &' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:16:7: warning: initializing non-owner argument of type 'pointer' (aka 'int *') with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:17:9: warning: initializing non-owner argument of type 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:18:6: warning: initializing non-owner argument of type 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:21:3: warning: initializing non-owner 'S *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:22:7: warning: initializing non-owner argument of type 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
own3.cpp:23:7: warning: initializing non-owner argument of type 'void *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
EOF

flow_case openmp openmp-exception-escape omp.cpp -fopenmp <<'EOF'
omp.cpp:7:3: warning: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
omp.cpp:9:3: warning: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
omp.cpp:11:3: warning: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
omp.cpp:15:3: warning: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
omp.cpp:17:31: warning: an exception thrown inside of the OpenMP 'parallel for' region is not caught in that same region [openmp-exception-escape]
omp.cpp:19:3: warning: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
omp.cpp:21:5: warning: an exception thrown inside of the OpenMP 'critical' region is not caught in that same region [openmp-exception-escape]
omp.cpp:28:3: warning: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
omp.cpp:37:3: warning: an exception thrown inside of the OpenMP 'parallel' region is not caught in that same region [openmp-exception-escape]
EOF

assert_eq "flow openmp off" "$("$BIN" --checks='-*,openmp-exception-escape' "$TMP/flow/omp.cpp")" ""

flow_case no-escape bugprone-no-escape ne2.c -fblocks <<'EOF'
ne2.c:7:21: warning: pointer 'p' with attribute 'noescape' is captured by an asynchronously-executed block [bugprone-no-escape]
ne2.c:8:24: warning: pointer 'p' with attribute 'noescape' is captured by an asynchronously-executed block [bugprone-no-escape]
ne2.c:8:24: warning: pointer 'r' with attribute 'noescape' is captured by an asynchronously-executed block [bugprone-no-escape]
ne2.c:17:21: warning: pointer 'p' with attribute 'noescape' is captured by an asynchronously-executed block [bugprone-no-escape]
EOF

flow_case single-work-item altera-single-work-item-barrier k2.cl -cl-std=CL2.0 <<'EOF'
k2.cl:2:15: warning: kernel function 'a' does not call 'get_global_id' or 'get_local_id' and will be treated as a single work-item [altera-single-work-item-barrier]
k2.cl:6:15: warning: kernel function 'e' does not call 'get_global_id' or 'get_local_id' and will be treated as a single work-item [altera-single-work-item-barrier]
k2.cl:7:58: warning: kernel function 'f' does not call 'get_global_id' or 'get_local_id' and will be treated as a single work-item [altera-single-work-item-barrier]
k2.cl:9:15: warning: kernel function 'g' does not call 'get_global_id' or 'get_local_id' and will be treated as a single work-item [altera-single-work-item-barrier]
EOF

flow_case boost-ranges boost-use-ranges br.cpp -std=c++17 <<'EOF'
br.cpp:7:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:8:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:9:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:11:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:12:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:14:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:15:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:16:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:18:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:19:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:20:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:22:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:23:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:24:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:26:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:27:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:28:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:29:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:32:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:34:3: warning: use a boost version of this algorithm [boost-use-ranges]
br.cpp:35:3: warning: use a boost version of this algorithm [boost-use-ranges]
EOF

flow_case boost-pointers boost-use-ranges br3.cpp -std=c++17 <<'EOF'
br3.cpp:7:3: warning: use a boost version of this algorithm [boost-use-ranges]
br3.cpp:8:3: warning: use a boost version of this algorithm [boost-use-ranges]
EOF
