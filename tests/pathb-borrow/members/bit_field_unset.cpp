// A bit-field that was never written is not initialized by a store to the one beside it in the same storage unit: the store sets
// its own bits only.
// EXIT: 1
// DIAG: uninitialized
// ALL: 1
struct Bits {
  unsigned cap : 31;
  unsigned inside : 1;
};
int main() {
  Bits b;
  b.cap = 3;
  return b.inside ? 1 : (int)b.cap - 3;
}
