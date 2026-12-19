// EXIT: 0
// DIAG: ok: local lifetime checks passed
// size(), empty(), capacity() and max_size() read only the container's header (its pointers and counts), not the element storage: they do
// not conflict with a live mutable element reference, nor with a live iterator. The reference is used after them.
#include <deque>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
extern "C" long h_vector() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &x = v[0];
  long n = (long)v.size() + (long)v.capacity() + (long)v.max_size();
  if (v.empty()) n = 0;
  x = (int)n;
  return x + (long)v.size();
}
extern "C" long h_vector_iterator() {
  std::vector<int> v;
  v.push_back(1);
  auto it = v.begin();
  long n = (long)v.size();
  *it = (int)n;
  return *it;
}
extern "C" long h_vector_elems() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[0];
  int &b = v[1];
  for (long i = 0; i < (long)v.size(); i++) a += (int)i;
  b = a + (int)v.size();
  return b;
}
extern "C" long h_string() {
  std::string s("abc");
  char &c = s[0];
  long n = (long)s.size() + (long)s.length() + (long)s.capacity() + (long)s.max_size();
  if (s.empty()) n = 0;
  c = 'x';
  return c + n;
}
extern "C" long h_deque() {
  std::deque<int> d;
  d.push_back(1);
  int &x = d[0];
  long n = (long)d.size();
  if (d.empty()) n = 0;
  x = (int)n;
  return x;
}
extern "C" long h_map() {
  std::map<int, int> m;
  m[1] = 2;
  int &x = m[1];
  long n = (long)m.size();
  if (m.empty()) n = 0;
  x = (int)n;
  return x;
}
extern "C" long h_unordered_map() {
  std::unordered_map<int, int> m;
  m[1] = 2;
  int &x = m[1];
  long n = (long)m.size();
  x = (int)n;
  return x;
}
extern "C" long h_nested() {
  std::vector<std::vector<int>> vv;
  vv.resize(1);
  std::vector<int> &inner = vv[0];
  long n = (long)vv.size();
  inner.push_back((int)n);
  return (long)inner.size() + (long)vv.size();
}
int main() { return (int)(h_vector() + h_string()); }
