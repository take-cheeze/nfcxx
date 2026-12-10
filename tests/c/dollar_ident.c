// EXPECT: 42
// GCC: dollar_ident_gcc.c
// `$` in external names (GNU C; mrustc's C names its closures' and generics' functions with it), defined and called
// across this backend's objects and gcc's: the symbols must keep their `$`
// ELF-ONLY: `$` in a Mach-O symbol is not tested
int from_gcc$sum(int a, int b);
int here$twice(int a) { return a * 2; }
int (*here$ptr)(int) = here$twice;
int main(void) { return from_gcc$sum(here$ptr(10), 22); }
