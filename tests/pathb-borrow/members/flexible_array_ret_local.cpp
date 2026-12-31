// A reference to a header member of a local struct with a flexible array member does not leave the function.
// EXIT: 1
// DIAG: inactive-loan: &_Z6lenrefR3Str
// ALL: 1
struct Str { unsigned long len; const char *owner; char c[]; };
unsigned long &lenref(Str &s) { return s.len; }
unsigned long *leak() { Str s; s.len = 1; s.owner = 0; return &lenref(s); }
int main() { return (int)*leak(); }
