// A reference to the long double member of a local struct does not leave the function.
// EXIT: 1
// DIAG: inactive-loan: &_Z5totalR3Acc
// ALL: 1
struct Acc { long double sum; int n; };
long double &total(Acc &a) { return a.sum; }
long double *leak() { Acc a; a.sum = 1; a.n = 1; return &total(a); }
int main() { return (int)*leak(); }
