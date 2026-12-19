// EXIT: 0
// std::vector<bool>: operator[] (a _Bit_reference that holds a word pointer into the vector's bits, or a bool for a const vector), the
// reference's assignment, conversion and flip, push_back, resize, assign, flip, and iteration with _Bit_iterator / _Bit_const_iterator.
#include <vector>
static int count(const std::vector<bool> &v) {
  int c = 0;
  for (bool b : v) c += b;
  for (std::size_t i = 0; i < v.size(); ++i) c += v[i] ? 1 : 0;
  return c;
}
static void fill(std::vector<bool> &v) {
  v.assign(4, false);
  v[1] = true;
  v[2] = !v[1];
  v[3] = v[1];
  v.push_back(true);
  v.resize(8, false);
  v[5].flip();
  for (auto it = v.begin(); it != v.end(); ++it) *it = !*it;
  v.flip();
}
static std::vector<bool> make(int n) {
  std::vector<bool> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i) v.push_back((i & 1) != 0);
  return v;
}
int main() {
  std::vector<bool> v(3, true);
  fill(v);
  std::vector<bool> w = make(4);
  return count(v) + count(w) >= 0 ? 0 : 1;
}
