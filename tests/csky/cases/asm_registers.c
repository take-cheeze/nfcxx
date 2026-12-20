// EXPECT: 42
// C-SKY register constraints "a" and "b", and clobbers of r0 to r7 and lr
__attribute__((noinline)) int f(int x, int y) {
  int a, b, c;
  __asm__("addi %0, %1, 1" : "=a"(a) : "a"(x));
  __asm__("addu %0, %1, %2" : "=a"(b) : "a"(y), "b"(a));
  __asm__ volatile("movi r0, 1\n\tmovi r1, 2\n\tmovi r2, 3\n\tmovi r3, 4\n\taddu %0, %1, r0\n\taddu %0, %0, r3"
                   : "=r"(c) : "r"(b) : "r0", "r1", "r2", "r3");
  __asm__ volatile("movi r4, 100\n\tmovi r5, 1\n\tmovi r6, 1\n\tmovi r7, 1\n\taddu %0, %0, r4" : "+r"(c) :: "r4", "r5", "r6", "r7", "lr", "memory");
  return c;
}
int main(void) { return f(2, 10) == 118 ? 42 : 1; }
