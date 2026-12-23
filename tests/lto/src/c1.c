/* unit 1 of the C program: main. See tests/lto/run.sh. */
#include <stdio.h>
extern int counter;                 /* defined by c2.c, after this unit in the merged module */
int twice(int);                     /* c2.c: inlined into main by -flto */
int outside(int);                   /* c3.c, compiled without -flto; c2.c has a static function of the same name */
int pick(void);                     /* c2.c's strong definition wins over the weak one below */
__attribute__((weak)) int pick(void) { return 1; }
__attribute__((weak)) int absent(void);   /* never defined: stays a weak reference */
static int helper(int x) { return x + 1; }          /* c2.c has another helper */
static const char *name(void) { return "c1"; }      /* and another name */
static int table[3] = { 1, 2, 3 };                  /* and another table */
int (*indirect)(int) = helper;
int main(void) {
  int ok = 1;
  ok &= twice(helper(20)) == 42;
  ok &= indirect(1) == 2;
  ok &= outside(5) == 105;
  ok &= pick() == 2;
  ok &= counter == 7;
  ok &= table[2] == 3;
  ok &= absent == 0;
  printf("%s %d %d %d\n", name(), twice(4), outside(1), counter);
  return ok ? 0 : 1;
}
