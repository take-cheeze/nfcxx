// EXPECT: 0
// A throw from a call that passes arguments on the stack (the seventh integer argument on x86-64), caught in a function
// that keeps values in callee-saved registers. The unwinder enters the landing pad with the stack pointer of the call,
// below the outgoing arguments; the epilogue's pops of the callee-saved registers must not read those arguments.
// dn2cpp's catch handlers around dn2cpp_str_compare_sub (seven arguments) corrupted their callers' registers this way.
struct E { int k; };
__attribute__((noinline)) int sub7(const char* a, int b, const char* c, int d, int e, int f, int g) {
  if (g < 0 || b + d > e) throw E{b};
  return a[0] + c[0] + f + g;
}
static const char* lit = "AOORE";
static int notes;
__attribute__((noinline)) void note(int k) { notes += k; }
__attribute__((noinline)) const char* ord(const char* a, int b, const char* c, int d, int e) {
  const char* r = nullptr;
  try {
    r = sub7(a, b, c, d, e, 4, 0x5a5a) > 0 ? "ok" : "no";
  } catch (E& ex) {
    int k = ex.k;
    note(k);
    r = k ? lit : nullptr;
    note(k);
  }
  return r;
}
int main() {
  int bad = 0;
  for (int i = 0; i < 3; i++) {
    const char* x = ord("ab", 1, "ab", 1, 100);  // no throw
    const char* y = ord("ab", 1, "ab", 3, 2);    // throws
    const char* z = ord("ab", 3, "ab", 3, 5);    // throws
    const char* w = ord("ab", 1, "ab", 1, 100);
    if (x[0] != 'o' || y[0] != 'A' || z[0] != 'A' || w[0] != 'o' || i < 0) bad++;
  }
  return bad + (notes != 24 ? 100 : 0);
}
