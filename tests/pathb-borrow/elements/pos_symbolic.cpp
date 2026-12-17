// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Indices that are provably different elements of one vector: one variable's value plus different constants, however many
// conversions and constants are between them, and a variable the loop does not change.
#include <vector>
static int use(int &a, int &b) { return a + b; }
extern "C" int widened(unsigned i) {
  std::vector<int> v(8);
  int &a = v[(unsigned long)i];
  int &b = v[(unsigned long)i + 1];
  return use(a, b);
}
extern "C" int widened_inside(unsigned i) {
  std::vector<int> v(8);
  int &a = v[(unsigned long)i];
  int &c = v[(unsigned long)(i + 2)];
  return use(a, c);
}
extern "C" int below(unsigned i) {
  std::vector<int> v(8);
  int &a = v[i];
  int &b = v[i - 1];
  return use(a, b);
}
extern "C" int signed_index(int k) {
  std::vector<int> v(8);
  int &a = v[k];
  int &b = v[k + 1];
  return use(a, b);
}
extern "C" int copied(unsigned i) {
  std::vector<int> v(8);
  unsigned j = i;
  int &a = v[j + 1];
  int &b = v[i];
  return use(a, b);
}
extern "C" int stepping(unsigned n) {
  std::vector<int> v(8);
  int s = 0;
  for (unsigned i = 0; i + 1 < n; i += 2) {
    int &a = v[i];
    int &b = v[i + 1];
    s += use(a, b);
  }
  return s;
}
extern "C" int fixed_in_loop(unsigned i, unsigned n) {
  std::vector<int> v(8);
  int s = 0;
  for (; n > 0; --n) {
    int &a = v[i];
    int &b = v[i + 1];
    s += use(a, b);
  }
  return s;
}
int main() { return widened(1) + widened_inside(1) + below(2) + signed_index(1) + copied(1) + stepping(4) + fixed_in_loop(1, 2); }
