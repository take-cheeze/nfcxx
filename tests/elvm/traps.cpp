// EXPECT-TRAP: div0
// Division by zero traps (the IR's checked division): the program prints "trap: div0" and stops.
#include <cstdio>
static volatile int zero = 0;
int main() {
  printf("before\n");
  return 10 / zero;
}
