// The copy holds the pointer the source held: a local's address, which dies with the local.
// EXIT: 1
// DIAG: use-after-scope: xs
// ALL: 1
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
  It *keep = nullptr;
  int s = 0;
  It out;
  {
    int xs[3] = {1, 2, 3};
    Range r{3, It()};
    r.n = 3;
    r.first.cur = xs;
    r.first.last = xs + 3;
    out = r.begin();
  }
  s = *out.cur;
  return s == 1 ? 0 : 1;
}
