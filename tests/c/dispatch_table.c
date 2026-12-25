/* `goto *table[op]` where every dispatch loads from one constant table: the switch is on the index (scripts/pathb-ssa.rb,
   direct_dispatch).  run2's table changes and run3 also jumps to a label that no table has: theirs is on the labels' numbers.
   EXPECT: 0 */
static int run(const unsigned char *p, int x) {
  static const void *const tab[] = { &&halt, &&inc, &&dbl, &&neg, &&sub, &&inc, &&jz, &&sq };
#define NEXT goto *(void *)tab[*p++ & 7]
  NEXT;
halt: return x;
inc: x++; NEXT;
dbl: x *= 2; NEXT;
neg: x = -x; NEXT;
sub: x -= 3; NEXT;
jz: if (x == 0) p++; NEXT;
sq: x *= x; NEXT;
}
static int run2(const unsigned char *p, int x) {
  static const void *tab[] = { &&halt, &&inc, &&dbl, &&neg, &&sub, &&sq };
#undef NEXT
#define NEXT goto *(void *)tab[*p++]
  if (x > 100) tab[1] = &&dbl;
  NEXT;
halt: return x;
inc: x++; NEXT;
dbl: x *= 2; NEXT;
neg: x = -x; NEXT;
sub: x -= 3; NEXT;
sq: x *= x; NEXT;
}
static int run3(const unsigned char *p, int x) {
  static const void *const tab[] = { &&halt, &&inc, &&dbl, &&neg, &&sub, &&sq };
  const void *last = &&out;
  NEXT;
halt: goto *(void *)last;
inc: x++; NEXT;
dbl: x *= 2; NEXT;
neg: x = -x; NEXT;
sub: x -= 3; NEXT;
sq: x *= x; NEXT;
out: return x + 1000;
}
int main(void) {
  static const unsigned char a[] = {1, 2, 3, 4, 5, 6, 7, 2, 0}, z[] = {6, 1, 1, 0}, b[] = {1, 1, 2, 3, 4, 0};
  volatile int five = 5, big = 200;
  int want = five;                     /* a: ((-(5+1)*2 - 3 + 1)^2) * 2 */
  want = -((want + 1) * 2) - 3 + 1; want = want * want * 2;
  if (run(a, five) != want) return 1;
  if (run(z, five - 5) != 1 || run(z, five) != 7) return 2;
  if (run2(b, five) != -17) return 3;
  if (run2(b, big) != -(200 * 8) - 3) return 4;   /* the table's inc is a dbl from here on */
  if (run2(b, five) != -43) return 5;
  if (run3(b, five) != 1000 - 17) return 6;
  return 0;
}
