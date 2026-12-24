// LONG-DOUBLE-16: needs a 16-byte long double (x87 extended or IEEE quad); Apple arm64 long double is double
/* EXPECT: 0 */
/* no_return_value.c for a long double result. */
static int g;
long double f_ld(int m) { g += m; }
long double f_early(int m) { if (m > 0) return m; g += 1; }
int main(void) {
  f_ld(5); f_early(-1);
  return g == 6 && f_early(3) == 3 ? 0 : 1;
}
