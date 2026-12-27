// A class object in a register operand is its bytes, also when it has a conversion function (Highway's float16_t).
struct Half {
  union { short bits; unsigned short u; };
  Half() = default;
  constexpr Half(short b) : bits(b) {}
  constexpr operator int() const { return -1; }
};
struct Pair { int a, b; };
template <class T> void keep(T &&o) { asm volatile("" : "+r"(o) : : "memory"); }
Pair make(int a, int b) { return {a, b}; }
int main() {
  Half h(7);
  keep(h);
  Pair p{1, 2};
  keep(p);
  asm("addl $5, %k0" : "+r"(p));
  Half o;
  asm("movw %w1, %w0" : "=r"(o) : "r"(h));
  long l, m;
  asm("movq %1, %0" : "=r"(l) : "r"(p));
  asm("movq %1, %0" : "=r"(m) : "r"(make(3, 4)));
  return h.bits == 7 && p.a == 6 && p.b == 0 && o.bits == 7 && l == 6 && m == (4L << 32 | 3) ? 0 : 1;
}
