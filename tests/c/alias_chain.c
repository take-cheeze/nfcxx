// EXPECT: 0
// ELF-ONLY: alias is not supported on Darwin
/* an alias of an alias is one of the function or object itself */
int foo (void) { return 42; }
int bar (void) __attribute__ ((alias ("foo")));
int baz (void) __attribute__ ((alias ("bar")));
int one = 1;
extern int two __attribute__ ((alias ("one")));
extern int three __attribute__ ((alias ("two")));
int main (void) { return baz () != 42 || three != 1; }
