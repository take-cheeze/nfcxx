// Pointer subtraction reads no memory: its result is an integer with no provenance.
// EXIT: 0
// DIAG:
// ALL: 0
long span(const int *a, const int *b) { return b - a; }
int main() {
  int xs[4] = {1, 2, 3, 4};
  return (int)span(&xs[0], &xs[3]) - 3;
}
