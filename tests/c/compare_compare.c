// EXPECT: 0
/* the result of a comparison is an int in C: a second comparison with it has a sign */
__attribute__ ((noinline)) static int lt (int a, int b, int c) { return (a < b) < c; }
__attribute__ ((noinline)) static int ge (int a, int b, int c) { return (a == b) >= c; }
__attribute__ ((noinline)) static int no (int a, int c) { return !a > c; }
__attribute__ ((noinline)) static int both (int a, int b, int c) { return (a && b) <= c; }
__attribute__ ((noinline)) static int mask (int f, unsigned long i) { return ((i >> 0) < i) < ((f < 11) ^ -1); }
__attribute__ ((noinline)) static int big (int a, int b, unsigned c) { return (a < b) < c; }
int main (void)
{
  if (lt (1, 2, -1) || lt (1, 2, 1) || !lt (1, 2, 2) || !lt (2, 1, 1)) return 1;
  if (!ge (1, 2, -5) || !ge (1, 1, 1) || ge (1, 2, 1)) return 2;
  if (!no (3, -1) || no (0, 1) || !no (0, -7)) return 3;
  if (both (1, 1, -1) || !both (1, 1, 1) || both (0, 1, -1)) return 4;
  if (mask (1, 7)) return 5;
  if (!big (1, 2, -1)) return 6;
  return 0;
}
