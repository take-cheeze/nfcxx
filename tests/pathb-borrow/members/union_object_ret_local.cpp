// A reference to a member of a union object that is a local of the callee does not leave it.
// EXIT: 1
// DIAG: inactive-loan: &_Z4pickR4Cell
// ALL: 1
union Cell { long n; int *p; };
long &pick(Cell &c) { return c.n; }
long *leak() { Cell c; c.n = 1; return &pick(c); }
int main() { return (int)*leak(); }
