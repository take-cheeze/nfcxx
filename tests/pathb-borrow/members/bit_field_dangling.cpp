// The pointer member of a struct with bit-fields is followed as any other: it outlives the object it points to.
// EXIT: 1
// DIAG: inactive-loan
// ALL: 1
struct Bits {
  int *p = nullptr;
  unsigned cap : 31;
  unsigned inside : 1;
  Bits() : cap(0), inside(0) {}
};
void point(Bits &b, int *to) { b.p = to; b.inside = 1; }
int main() {
  Bits b;
  {
    int cell = 1;
    point(b, &cell);
  }
  return b.inside ? *b.p : 0;
}
