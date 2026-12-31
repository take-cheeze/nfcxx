// A pointer stored into such a struct is stored into external memory, which the checker does not follow: the function that
// stores its argument there has no summary, so the caller whose local would dangle there is refused (never accepted).
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
struct State {
  const int *cur;
  long slots[1024];
  int used;
};
void aim(State &s, const int *p) { s.cur = p; }
int peek(State &s) { return *s.cur; }
int main() {
  State *s = new State();
  {
    int x = 4;
    aim(*s, &x);
  }
  int r = peek(*s);
  delete s;
  return r;
}
