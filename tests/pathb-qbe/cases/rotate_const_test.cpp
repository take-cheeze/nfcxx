// A loop that can only run for i = 0: its next value is the constant 1, and QBE's loop rotation copies the test `1 < 1` to the
// end of the loop. The x86 selector took such a test of two constants for impossible (an assertion).
// EXPECT: 11
volatile unsigned one = 1, none = 0;
static int skip(unsigned from) { for (unsigned i = from; i < 1; ++i) ; return 5; }
int count(unsigned from) { int c = 0; for (unsigned i = from; i < 1; ++i) c++; return c; }
int main() {
  long n = 0;
  for (unsigned i = 1 + none; i < 1; ++i) n++;
  for (unsigned i = 1 + none; i < 1; ++i) { }
  return skip(one) + skip(none) + count(none) + count(one);
}
