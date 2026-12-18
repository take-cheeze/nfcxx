// A function with no summary is checked on its own: the pointers its by-value argument holds are external memory there, as its
// pointer parameters are, so it may pass them to operator delete or compare them.
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct Cur { int *p; int *end; };
Cur mk(int *p) { Cur c{p, p}; return c; }
void drop(Cur c) { delete c.p; }
int span(Cur c) { return c.p != c.end; }
int main() { return 0; }
