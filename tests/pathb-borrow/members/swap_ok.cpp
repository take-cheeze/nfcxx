// A swap of two objects' pointer members (a container's _M_swap_data): each takes the pointers the other held,
// (into 0 OFF (loaded 1 OFF)) and (into 1 OFF (loaded 0 OFF)). After the swap, a points into y and b into x.
// EXIT: 0
// ALL: 0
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
  int y[2] = {3, 4};
  Span a{x, x + 2};
  Span b{y, y + 2};
  a.swap(b);
  return *a.first - 3 + *b.first - 1;
}
