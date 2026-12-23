/* unit 2 of the C program. Its internal names are unit 1's, with other meanings. */
int counter = 3;
static int helper(int x) { return x * 7; }
static const char *name(void) { return "c2"; }
static int table[3] = { 4, 5, 6 };
/* not the outside() that c1.c calls. noinline: the attribute stands before the linkage in the IR, where the merge once
   missed that the function is internal */
__attribute__((noinline)) static int outside(int x) { return x - 1000; }
int pick(void) { return 2; }
int twice(int x) {
  counter = table[0] + (name()[1] - '2') + 3;        /* 7 */
  return helper(x) - 5 * x + (outside(1000) ? 1 : 0);
}
