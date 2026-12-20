// EXPECT: 42
// GNU inline asm: asm goto, "r", "g", "i", "n", "m" and tied operands, clobbers
#include <stdint.h>
__attribute__((noinline)) int g(int x) {
  __asm__ goto("jbez %0, %l[zero]\n\tjblz %0, %l1" : : "r"(x) : : zero, neg);
  return 3;
zero: return 1;
neg: return 2;
}
__attribute__((noinline)) int c(int x) {
  int y, z = 5;
  __asm__("addi %0, %1, 1" : "=&r"(y) : "r"(x) : "cc");
  __asm__("addu %0, %0, %1" : "+r"(z) : "g"(y));
  __asm__("addi %0, %0, %1" : "+r"(z) : "i"(7));
  __asm__ volatile("addi %0, %0, %1" : "+r"(z) : "n"(11));
  int m = 100;
  __asm__ volatile("ld.w r12, %1\n\taddu %0, %0, r12" : "+r"(z) : "m"(m) : "r12", "memory");
  __asm__ volatile("movi r12, 1\n\taddu %0, r12, r12" : "=r"(y) :: "r12");
  __asm__("mov %0, %1" : "=r"(y) : "0"(y + 1));
  return z * 10 + y;
}
int mem(int x) { int m = x + 100, z; __asm__("ld.w %0, %1" : "=r"(z) : "m"(m)); return z; }
int sto(int *p) { __asm__("st.w %1, %0" : "=m"(*p) : "r"(7)); return *p; }
int main(void) {
  int v = 1;
  return g(0) == 1 && g(-4) == 1 && g(9) == 3 && c(2) == 1263 && mem(5) == 105 && sto(&v) == 7 ? 42 : 1;
}
