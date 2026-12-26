#include <stdexcept>
#include <string>
thread_local std::string tls_name = "tls";
thread_local int tls_int = 5;
int common_like = 42;
extern "C" { int early_order[4]; int early_count; }
__attribute__((constructor(101))) static void c101() { early_order[early_count++] = 101; }
int sect_b __attribute__((section("mysect"))) = 31;
int from_b(int x) { if (x < 0) throw std::runtime_error("neg"); return x; }
inline int shared_inline(int x) { static int calls = 0; return x + ++calls; }
int b_shared(int x) { return shared_inline(x); }
