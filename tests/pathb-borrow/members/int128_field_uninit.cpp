// The 16 bytes of an __int128 member are required as a field's are: passing the struct with the member unset is reported.
// EXIT: 1
// DIAG: uninitialized
// ALL: 1
struct Slot { long tag; __int128 off; int *p; };
__int128 get(const Slot &s) { return s.off; }
int main() {
  int x = 0;
  Slot s;
  s.tag = 1;
  s.p = &x;
  return (int)get(s);
}
