// EXIT: 1
// DIAG: deque_same: loan-conflict
// DIAG: deque_push: loan-conflict
// DIAG: string_same: loan-conflict
// DIAG: string_push: loan-conflict
// DIAG: front_same: loan-conflict
// DIAG: back_first: loan-conflict
// The same element twice, and a mutation, for std::deque and std::string; front() is element 0, back() is any element.
#include <deque>
#include <string>
#include <vector>
static int use(int &a, int &b) { return a + b; }
static int usec(char &a, char &b) { return a + b; }
extern "C" int deque_same() {
  std::deque<int> d;
  d.push_back(1);
  d.push_back(2);
  return use(d[1], d[1]);
}
extern "C" int deque_push() {
  std::deque<int> d;
  d.push_back(1);
  int &a = d[0];
  d.push_back(2);
  return a;
}
extern "C" int string_same() {
  std::string s = "abc";
  return usec(s[1], s[1]);
}
extern "C" int string_push() {
  std::string s = "abc";
  char &c = s[0];
  s.push_back('d');
  return c;
}
extern "C" int front_same() {
  std::vector<int> v;
  v.push_back(1);
  return use(v.front(), v[0]);
}
extern "C" int back_first() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  return use(v.back(), v[1]);
}
int main() { return deque_same() + deque_push() + string_same() + string_push() + front_same() + back_first(); }
