// EXPECT: 0
// OUT: hello, elvm
// OUT: 42 -7 ff 0x10 [  abc] [12   ] 000123 %
// printf from lib/elvm/elvm_rt.c: the conversions it knows, widths and flags.
#include <cstdio>
int main() {
  puts("hello, elvm");
  printf("%d %d %x %p [%5s] [%-5d] %06ld %%\n", 42, -7, 255u, (void*)16, "abc", 12, 123L);
  return 0;
}
