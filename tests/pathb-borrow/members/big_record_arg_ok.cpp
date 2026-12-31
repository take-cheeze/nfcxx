// A struct of over 4096 bytes has no record (the checker keeps a state for each byte of what it follows). A reference to one
// is external memory to the function, which reads and writes it and passes it on; the callers pass an object of the heap.
// EXIT: 0
// DIAG: (args (external (struct "State")))
// ALL: 0
struct State {
  const int *cur;
  long slots[1024];
  int used;
};
int used(const State &s) { return s.used; }
void put(State &s, long v) { s.slots[s.used++] = v; }
long top(State &s) { return used(s) > 0 ? s.slots[s.used - 1] : -1; }
const int *cursor(State &s) { return s.cur; }
int main() {
  State *s = new State();
  put(*s, 7);
  long t = top(*s);
  const int *c = cursor(*s);
  delete s;
  return t == 7 && c == 0 ? 0 : 1;
}
