// EXIT: 1
// A header read does not make a call that may reallocate, move or free the elements safe: each of these conflicts with the live element
// reference, whether or not a size() came before it.
// DIAG: n_push_back: loan-conflict
// DIAG: n_resize: loan-conflict
// DIAG: n_reserve: loan-conflict
// DIAG: n_clear: loan-conflict
// DIAG: n_string_push_back: loan-conflict
// DIAG: n_string_append: loan-conflict
// DIAG: n_string_reserve: loan-conflict
// DIAG: n_deque_push_back: loan-conflict
// DIAG: n_vector_size_then_push: loan-conflict
// DIAG: n_data: loan-conflict
#include <deque>
#include <string>
#include <vector>
extern "C" int n_push_back() {
  std::vector<int> v;
  v.push_back(1);
  int &x = v[0];
  long n = (long)v.size();
  v.push_back((int)n);
  return x;
}
extern "C" int n_resize() {
  std::vector<int> v;
  v.push_back(1);
  int &x = v[0];
  v.resize(v.size() + 100);
  return x;
}
extern "C" int n_reserve() {
  std::vector<int> v;
  v.push_back(1);
  int &x = v[0];
  v.reserve(v.capacity() * 2 + 1);
  return x;
}
extern "C" int n_clear() {
  std::vector<int> v;
  v.push_back(1);
  int &x = v[0];
  if (!v.empty()) v.clear();
  return x;
}
extern "C" int n_string_push_back() {
  std::string s("a");
  char &c = s[0];
  long n = (long)s.size();
  s.push_back('b');
  return c + (int)n;
}
extern "C" int n_string_append() {
  std::string s("a");
  char &c = s[0];
  s.append("bcd");
  return c + (int)s.size();
}
extern "C" int n_string_reserve() {
  std::string s("a");
  char &c = s[0];
  s.reserve(s.capacity() + 64);
  return c;
}
extern "C" int n_deque_push_back() {
  std::deque<int> d;
  d.push_back(1);
  int &x = d[0];
  long n = (long)d.size();
  d.push_back((int)n);
  return x;
}
extern "C" int n_vector_size_then_push() {
  std::vector<int> v;
  v.push_back(1);
  int &x = v[0];
  for (long i = 0; i < (long)v.size() && i < 3; i++) v.push_back(2);
  return x;
}
extern "C" int n_data() {
  std::vector<int> v;
  v.push_back(1);
  int &x = v[0];
  long n = (long)v.size();
  int *p = v.data();
  *p = (int)n;
  return x;
}
int main() { return n_push_back(); }
