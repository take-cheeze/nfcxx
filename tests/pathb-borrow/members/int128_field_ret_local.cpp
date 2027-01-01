// A reference to the __int128 member of a local struct does not leave the function (the layout of Slot gives pick a summary).
// EXIT: 1
// DIAG: inactive-loan: &_Z4pickR4Slot
// ALL: 1
struct Slot { long tag; __int128 off; int *p; };
__int128 &pick(Slot &s) { return s.off; }
__int128 *leak() { Slot s; s.tag = 1; s.off = 2; s.p = 0; return &pick(s); }
int main() { return (int)*leak(); }
