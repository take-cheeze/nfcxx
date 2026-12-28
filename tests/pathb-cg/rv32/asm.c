/* GNU inline asm for --target=rv32, rv32i: the operand kinds, register variables, asm goto and CSRs (cross.sh). */
#include <stdio.h>

static int load(const int *p) {
  int r;
  asm volatile("lw %0, %1" : "=r"(r) : "m"(*p));
  return r;
}

static int add3(int a, int b) {
  int r;
  asm("add %0, %1, %2\n\taddi %0, %0, %3" : "=&r"(r) : "r"(a), "r"(b), "I"(-1000));
  return r;
}

static unsigned rw(unsigned v) {
  asm("slli %0, %0, 1\n\taddi %0, %0, %[one]" : "+r"(v) : [one] "i"(1));
  return v;
}

static void stores(int *p) {
  asm volatile("sw %z1, 0(%0)" : : "r"(p), "rJ"(0) : "memory");
  asm volatile("sw %z1, 4(%0)" : : "r"(p), "rJ"(p[2]) : "memory");
}

static int write_call(const char *s, int n) {
  register int a0 asm("a0") = 1;
  register const char *a1 asm("a1") = s;
  register int a2 asm("a2") = n;
  register int a7 asm("a7") = 64; /* Linux's write, which qemu-riscv32 runs */
  asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
  return a0;
}

static int sign(int x) {
  asm goto("bltz %0, %l[neg]" : : "r"(x) : : neg);
  return 1;
neg:
  return -1;
}

static int pressure(int a, int b, int c, int d) {
  int r;
  asm("add %0, %1, %2\n\tadd %0, %0, %3\n\tadd %0, %0, %4" : "=r"(r) : "r"(a), "r"(b), "r"(c), "r"(d)
      : "t0", "t1", "t2", "t3", "t4", "t5", "t6", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "s1", "s2");
  return r;
}

int main(void) {
  int v[3] = {7, 8, 9};
  printf("%d %d %u\n", load(&v[1]), add3(2000, 30), rw(20));
  stores(v);
  printf("%d %d %d\n", v[0], v[1], v[2]);
  fflush(stdout);
  int n = write_call("ecall\n", 6);
  printf("%d %d %d %d\n", n, sign(5), sign(-5), pressure(1, 2, 3, 4));
  asm volatile("nop");
  asm volatile("fence iorw, iorw" ::: "memory");
  asm volatile("fence.i");
  unsigned c1, c2;
  asm volatile("csrr %0, cycle" : "=r"(c1));
  for (volatile int i = 0; i < 100; i++) asm volatile("nop");
  asm volatile("csrr %0, cycle" : "=r"(c2));
  printf("%d\n", c2 > c1);
  return 0;
}
