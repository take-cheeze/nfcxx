// A local of over 4096 bytes is still refused: its bytes are not followed, so nothing is said of a pointer into it.
// EXIT: 3
// DIAG: local byte-range analysis requires slot sizes from 1 to 4096
// ALL: 3
struct State {
  const int *cur;
  long slots[1024];
  int used;
};
int used(const State &s) { return s.used; }
int main() {
  State s;
  s.used = 0;
  return used(s);
}
