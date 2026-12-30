# Differences from clang-tidy 23 found on real sources; sourced by ../run.sh
# after real.sh, whose real_case it uses.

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
