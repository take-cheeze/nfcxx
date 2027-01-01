# Differences from clang-tidy 23 found on real sources; sourced by ../run.sh
# after real.sh (the name sorts later), whose real_case it uses.

mkdir -p "$TMP/real"

echo "=== real: callee_fnref ==="
cat > "$TMP/real/callee_fnref.cc" <<'REAL_EOF'
#include <cstdint>
#include <cxxabi.h>
#include <exception>
#include <vector>
void jit(int);
void run();
struct L { void callable(); };
template <class M> void method(const char*, M);
struct S { S(void (*)()) {} };
struct P { std::uintptr_t a; const char* n; };
struct Stmt : S { Stmt() : S(&run) {} int i = 0; };
struct Op { void (*f)(int); int o; };
void take(void (*)(int));
void g() {
  static const P p[] = {{reinterpret_cast<std::uintptr_t>(&jit), "a"}};
  const Op ops[] = {{jit, 1}, {&jit, 2}};
  take(&jit);
  method("callable", &L::callable);
  std::vector<int> vals;
  for (int v : vals) { (void)v; }
  abi::__cxa_get_globals();
}
constexpr Op glob{&jit, 0};
Op glob2{jit, 0};
REAL_EOF
real_case llvmlibc-callee-namespace "$TMP/real/callee_fnref.cc" \
  "11:31 15:60 16:22 16:33 17:3 17:9 18:3 18:23 20:14 21:3 23:20 24:10"

echo "=== real: nested_cond_first ==="
cat > "$TMP/real/nested_cond_first.cc" <<'REAL_EOF'
int f(int); struct S { int v; S(int); };
void g(int a, int b, int* p) {
  int x = a ? f(b ? 1 : 2) : 3;
  int y = a ? p[b ? 1 : 2] : (b + (a ? 1 : 0));
  S s = a ? S(b ? 1 : 2) : S(3);
  int z = f(a ? 1 : 2) ? 3 : 4;
  int w = a ? b : (a ? 1 : 2) ? 3 : 4;
  int q = (a ? 1 : 2) ? (b ? 1 : 2) : (a ? 3 : 4);
  int r = a ? (b ? (a ? 1 : 2) : (b ? 3 : 4)) : (b ? 1 : 2);
}
REAL_EOF
real_case readability-avoid-nested-conditional-operator "$TMP/real/nested_cond_first.cc" \
  "7:19 7:20 8:12 9:16 9:21"

echo "=== real: qualified_auto_llvm ==="
cat > "$TMP/real/qualified_auto_llvm.cc" <<'REAL_EOF'
#include <vector>
void f() {
  const std::vector<int> w; const std::vector<int*> v; const std::vector<const int*> u;
  for (auto& m : w) {}
  for (auto& p : v) {}
  for (auto p : v) {}
  for (auto p : u) {}
  for (auto& p : u) {}
  const int x = 0;
  auto& r = x;
  auto* q = &x;
  auto s = &x;
  auto&& t = x;
}
REAL_EOF
real_case llvm-qualified-auto "$TMP/real/qualified_auto_llvm.cc" \
  "6:8 7:8 12:3"

echo "=== real: qualified_auto_ref_to_pointer ==="
cat > "$TMP/real/qualified_auto_ref_to_pointer.cc" <<'REAL_EOF'
#include <vector>
void f() {
  const std::vector<int> w; const std::vector<int*> v; const std::vector<const int*> u;
  for (auto& m : w) {}
  for (auto& p : v) {}
  for (auto p : v) {}
  for (auto p : u) {}
  for (auto& p : u) {}
  const int x = 0;
  auto& r = x;
  auto* q = &x;
  auto s = &x;
  auto&& t = x;
}
REAL_EOF
real_case readability-qualified-auto "$TMP/real/qualified_auto_ref_to_pointer.cc" \
  "4:8 5:8 6:8 7:8 8:8 10:3 11:3 12:3"

echo "=== real: copy_source_u ==="
cat > "$TMP/real/copy_source_u.cc" <<'REAL_EOF'
#include <string>
#include <vector>
struct Node { std::vector<Node> items; std::string text; const std::string& get() const; };
const std::string& head_of(const Node&);
const std::string& nothing();
const std::string& by_int(int);
const std::string& by_ref(const std::string&);
Node make();
void use(const std::string&);
void f(const Node& x, Node& y, std::vector<Node> v, const std::string& s) {
  const std::string a = head_of(x); use(a);
  std::string b = head_of(y); use(b);
  std::string c = nothing(); use(c);
  std::string d = by_int(1); use(d);
  std::string e = by_ref(s); use(e);
  std::string g = x.get(); use(g);
  std::string h = y.get(); use(h);
  Node l; std::string i = head_of(l); use(i);
  std::string j = head_of(v[0]); use(j);
  std::string k = head_of(make()); use(k);
  std::string m = by_ref("abc"); use(m);
  for (const Node& it : v) { std::string n = head_of(it); use(n); }
  std::string o = head_of(x.items[0]); use(o);
}
REAL_EOF
real_case performance-unnecessary-copy-initialization "$TMP/real/copy_source_u.cc" \
  "13:15 16:15 17:15"

echo "=== real: copy_source_v ==="
cat > "$TMP/real/copy_source_v.cc" <<'REAL_EOF'
#include <string>
#include <vector>
#include <map>
struct N { const std::string& get(int) const; static const std::string& st(); static const std::string& st2(int); const std::string& get2(const std::string&) const; };
void use(const std::string&);
const std::string& two(const char*, int);
const std::string& fc(const char*);
void f(const N& x, const std::vector<std::string>& v, const std::map<int,std::string>& m, int i) {
  std::string a = x.get(1); use(a);
  std::string b = x.get(i); use(b);
  std::string c = v.at(0); use(c);
  std::string d = v[i]; use(d);
  std::string e = m.at(i); use(e);
  std::string g = N::st(); use(g);
  std::string h = N::st2(2); use(h);
  std::string k = x.get2("a"); use(k);
  std::string l = v.front(); use(l);
  std::string n = fc("x"); use(n);
  std::string o = two("x", 1); use(o);
}
REAL_EOF
real_case performance-unnecessary-copy-initialization "$TMP/real/copy_source_v.cc" \
  "9:15 10:15 11:15 12:15 13:15 14:15 17:15"

echo "=== real: copy_source_w ==="
cat > "$TMP/real/copy_source_w.cc" <<'REAL_EOF'
#include <string>
#include <vector>
struct N { const std::string& get2(const std::string&) const; const std::string& g3(const int&) const; const std::string& g4(const char*) const; std::string s; };
void use(const std::string&);
N make(); N glob;
struct H { N n; std::vector<std::string> v;
void f(const N& x, const std::string& s, int i, N* p) {
  std::string a = x.get2(s); use(a);
  std::string b = x.g3(1); use(b);
  std::string c = x.g3(i); use(c);
  std::string d = x.g4("q"); use(d);
  std::string e = make().get2(s); use(e);
  std::string g = glob.get2(s); use(g);
  std::string h = n.get2(s); use(h);
  std::string k = p->get2(s); use(k);
  std::string l = v.at(0); use(l);
  std::string m = v[x.s.size()]; use(m);
}
};
REAL_EOF
real_case performance-unnecessary-copy-initialization "$TMP/real/copy_source_w.cc" \
  "8:15 10:15 11:15 13:15 15:15"

echo "=== real: copy_source_x ==="
cat > "$TMP/real/copy_source_x.cc" <<'REAL_EOF'
#include <string>
#include <vector>
#include <memory>
struct N { const std::string& g() const; N sub() const; };
struct W { N n; N* pn; };
void use(const std::string&);
struct H { N n; N* pn; const std::string& mine() const;
void f(const W& w, const std::vector<N>& v, std::unique_ptr<N>& u, N* p, W* q, int i) {
  std::string a = w.n.g(); use(a);
  std::string b = v[0].g(); use(b);
  std::string c = v.at(i).g(); use(c);
  std::string d = (*p).g(); use(d);
  std::string e = u->g(); use(e);
  std::string h = q->n.g(); use(h);
  std::string k = w.pn->g(); use(k);
  std::string l = mine(); use(l);
  std::string m = this->mine(); use(m);
  std::string o = pn->g(); use(o);
  for (const N& it : v) { std::string r = it.g(); use(r); }
  const N& ref = w.n; std::string s = ref.g(); use(s);
  const N& ref2 = v[0]; std::string t = ref2.g(); use(t);
  N loc; std::string z = loc.g(); use(z);
}
};
REAL_EOF
real_case performance-unnecessary-copy-initialization "$TMP/real/copy_source_x.cc" \
  "12:15 19:39 21:37 22:22"

echo "=== real: misc_use_anonymous_namespace_decls ==="
cat > "$TMP/real/misc_use_anonymous_namespace_decls.cc" <<'REAL_EOF'
enum { None, One } mode = None;
enum : int { kA = 1 };
struct S { enum { X } x; };
void f() { enum { L1 } l = L1; (void)l; }
typedef enum { T1 } T;
namespace N { enum { Q }; }
static void a(int);
static void a(int);
static void a(int) {}
static void b() {}
static void b();
#define FN(n) static void n()
FN(c);
FN(c) {}
static int v;
extern int w;
static int w2 = 0;
REAL_EOF
real_case misc-use-anonymous-namespace "$TMP/real/misc_use_anonymous_namespace_decls.cc" \
  "7:13 8:13 9:13 10:13 11:13 13:4 14:4 15:12 17:12"

echo "=== real: cppcoreguidelines_use_enum_class_decls ==="
cat > "$TMP/real/cppcoreguidelines_use_enum_class_decls.cc" <<'REAL_EOF'
enum { None, One } mode = None;
enum : int { kA = 1 };
struct S { enum { X } x; };
void f() { enum { L1 } l = L1; (void)l; }
typedef enum { T1 } T;
namespace N { enum { Q }; }
static void a(int);
static void a(int);
static void a(int) {}
static void b() {}
static void b();
#define FN(n) static void n()
FN(c);
FN(c) {}
static int v;
extern int w;
static int w2 = 0;
REAL_EOF
real_case cppcoreguidelines-use-enum-class "$TMP/real/cppcoreguidelines_use_enum_class_decls.cc" \
  "1:1 2:1 3:12 4:12 5:9 6:15"

echo "=== real: reserved_system ==="
cat > "$TMP/real/reserved_system.cc" <<'REAL_EOF'
#include <new>
#include <stdexcept>
#include <cxxabi.h>
namespace std {
  void __throw_bad_alloc() { throw bad_alloc(); }
  void __throw_logic_error(const char* s) { throw logic_error(s); }
  void __mine();
  namespace __exception_ptr { class exception_ptr; }
}
extern "C" void __cxa_rethrow() { }
namespace __cxxabiv1 { extern "C" void __cxa_rethrow(); }
void __f(); void __f() {}
namespace __gnu_cxx {}
REAL_EOF
real_case cert-dcl51-cpp "$TMP/real/reserved_system.cc" \
  "7:8 12:6"

echo "=== real: bool_literal_numbers ==="
cat > "$TMP/real/bool_literal_numbers.cc" <<'REAL_EOF'
struct S { int osr; bool flag; int jump_if; };
void f(bool); void g(int);
bool h() { return 1; }
int k() { return 0; }
void m(bool jump_if, bool nb, S* s) {
  bool a = 1; bool b{0}; a = 0; s->flag = 1; f(1); f(0);
  s->osr = 1; s->jump_if = jump_if ? 1 : 0; g(1);
}
REAL_EOF
real_case modernize-use-bool-literals "$TMP/real/bool_literal_numbers.cc" \
  "3:19 6:12 6:22 6:30 6:43 6:48 6:54"

echo "=== real: signed_bitwise_member ==="
cat > "$TMP/real/signed_bitwise_member.cc" <<'REAL_EOF'
enum { FF_A = 1 };
struct P { int ctx;
  void f(bool w) {
    if (ctx & FF_A) {}
    if (w && (ctx & FF_A)) {}
    int a = ctx & FF_A;
  }
  void g(bool w);
};
void P::g(bool w) {
    if (ctx & FF_A) {}
    if (w && (ctx & FF_A)) {}
}
void q(int ctx, bool w) { if (w && (ctx & FF_A)) {} bool b = ctx & FF_A; }
REAL_EOF
real_case bugprone-signed-bitwise "$TMP/real/signed_bitwise_member.cc" \
  "4:9 5:15 6:13 11:9 12:15 14:37 14:62"

echo "=== real: static_constant_member ==="
cat > "$TMP/real/static_constant_member.cc" <<'REAL_EOF'
#include <string>
#include <cstdarg>
struct C { static int s; static constexpr int k = 1; enum { E }; static void m(); };
void f(C c, C* p, const std::string& s, size_t comma, int m1) {
  if (comma == s.npos || comma < m1) {}
  int a = c.s + p->k + c.E; c.m(); p->m();
  if (s.find('a') != s.npos) {}
  size_t r = s.substr(1, comma == s.npos ? comma : comma - 1).size();
}
REAL_EOF
real_case readability-static-accessed-through-instance "$TMP/real/static_constant_member.cc" \
  "5:16 6:11 6:17 6:24 6:29 6:36 7:22 8:35"

echo "=== real: decay_static_array ==="
cat > "$TMP/real/decay_static_array.cc" <<'REAL_EOF'
static const char SWZ[] = "xyzw"; char segs[4][2];
long g(const char* p) { long o = p - SWZ; long q = p - segs[0]; static unsigned char tm[8]; long r = reinterpret_cast<const unsigned char*>(p) - tm; char loc[4]; long s = p - loc; bool b = p == SWZ; const char* t = SWZ; return o + q + r + s + b + (t != nullptr); }
static int Four[4], Eight[4]; int g(bool w, int i) { return (w ? Four : Eight)[i]; }
REAL_EOF
real_case cppcoreguidelines-pro-bounds-array-to-pointer-decay "$TMP/real/decay_static_array.cc" \
  "2:38 2:56 2:146 2:176 2:195 2:216"

echo "=== real: const_private_state ==="
cat > "$TMP/real/const_private_state.cc" <<'REAL_EOF'
#include <memory>
#include <vector>
struct I { int slice; bool ok() const; }; template<class T> struct V { T* d; T get() const; T* data() const; };
class S {
  std::unique_ptr<I> u; int* q; int n; I o2; int a2[2]; int& r; V<int> v; V<I*> vp; std::vector<int*> ps; const I* ci; void (*fp)(); const char* cs;
public:
  int f1() { return u->slice; }
  bool f2() { return u != nullptr; }
  I* f3() { return u.get(); }
  int f4() { return a2[0]; }
  int f5() { return r; }
  int f6() { return v.get(); }
  int f7() { return o2.slice; }
  int f8() { return ci->slice; }
  void f9() { fp(); }
  char f10() { return cs[0]; }
  bool f11() { return ps.empty(); }
  int* f12() { return ps[0]; }
  bool f13() { return !q; }
  int f14() { return n + (q ? 1 : 0); }
  int* f15() { return &a2[0]; }
  int f16() { int* p = q; return p ? 1 : 0; }
};
REAL_EOF
real_case readability-make-member-function-const "$TMP/real/const_private_state.cc" \
  "11:7 13:7"

echo "=== real: const_private_arrow ==="
cat > "$TMP/real/const_private_arrow.cc" <<'REAL_EOF'
struct I { int slice; void run(); };
struct A { I* impl_; void a() { impl_->slice = 1; } void b() { impl_->run(); } };
class B { I* impl_; public: void a() { impl_->slice = 1; } void b() { impl_->run(); } };
struct C { I* impl_; private: int z; public: void a() { impl_->slice = 1; } };
class D { public: I* impl_; void a() { impl_->slice = 1; } };
struct E { void a() { impl_->slice = 1; } private: I* impl_; };
struct F { protected: I* impl_; public: void a() { impl_->slice = 1; } };
REAL_EOF
real_case readability-make-member-function-const "$TMP/real/const_private_arrow.cc" \
  "2:27 2:58 4:51 5:34"
