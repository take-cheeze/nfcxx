// After the swap, the outer span holds the inner array, which ends before the span is read: the summary's into
// effects carry the inner array's loan into the outer span.
// EXIT: 1
// ALL: 1
// DIAG: use-after-scope: y
struct Span {
  int *first;
  int *last;
  void swap(Span &o) {
    Span t;
    t.first = first;
    t.last = last;
    first = o.first;
    last = o.last;
    o.first = t.first;
    o.last = t.last;
  }
};
int main() {
  int x[2] = {1, 2};
  Span a{x, x + 2};
  {
    int y[2] = {3, 4};
    Span b{y, y + 2};
    a.swap(b);
  }
  return *a.first;
}
