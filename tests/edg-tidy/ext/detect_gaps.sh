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
