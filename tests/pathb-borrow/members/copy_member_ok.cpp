// A copy constructor copies an argument's pointer members: (into 0 0 (loaded 1 0)) for each. A begin() copies the
// iterator a container holds: (into 0 0 (loaded 1 BASE)) from the object at BASE within it. The caller's copy holds the
// pointer the source held.
// EXIT: 0
// DIAG: (returns void (into 0 0 (loaded 1 8 exact)) (into 0 8 (loaded 1 16 exact)))
// ALL: 0
struct It {
  int *cur;
  int *last;
  It() : cur(nullptr), last(nullptr) {}
  It(const It &o) : cur(o.cur), last(o.last) {}
};
struct Range {
  long n;
  It first;
  It begin() const { return first; }
};
int main() {
  int xs[3] = {1, 2, 3};
  Range r{3, It()};
  r.n = 3;
  r.first.cur = xs;
  r.first.last = xs + 3;
  It i = r.begin();
  int s = 0;
  while (i.cur != i.last) { s += *i.cur; i.cur++; }
  return s == 6 ? 0 : 1;
}
