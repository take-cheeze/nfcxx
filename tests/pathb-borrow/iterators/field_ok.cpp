// EXIT: 0
// A loop over one member of a reference parameter while another member is written: the write does not overlap the
// vector the iterators came from, so it does not end them.
#include <vector>
struct S { int count = 0; std::vector<int> v; };
static int f(S &s) {
  int t = 0;
  for (int &x : s.v) { s.count++; t += x; }
  return t;
}
int main() {
  S s;
  s.v.push_back(1);
  return f(s) + s.count == 2 ? 0 : 1;
}
