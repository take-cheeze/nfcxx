// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A local vector, the indices i and i + 1 of one local variable; strings and deques.
#include <deque>
#include <string>
#include <vector>
static void sw(int &a, int &b) { int t = a; a = b; b = t; }
static void swc(char &a, char &b) { char t = a; a = b; b = t; }
int main() {
  std::vector<int> v;
  for (int i = 0; i < 8; i++) v.push_back(i);
  unsigned i = 2;
  int &a = v[i];
  int &b = v[i + 1];
  sw(a, b);
  std::string s = "abc";
  swc(s[0], s[1]);
  std::deque<int> d;
  d.push_back(1);
  d.push_back(2);
  sw(d[0], d[1]);
  sw(d.front(), d[1]);
  sw(v.front(), v[1]);
  return 0;
}
