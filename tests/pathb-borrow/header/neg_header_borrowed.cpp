// EXIT: 1
// A header read while the container itself is mutably borrowed (a reference to the vector, not to one of its elements) conflicts with
// that borrow: only the loans of the elements are set aside.
// DIAG: b_assign_result: loan-conflict
// DIAG: b_string_assign_result: loan-conflict
#include <string>
#include <vector>
extern "C" long b_assign_result() {
  std::vector<int> v, w;
  w.push_back(1);
  std::vector<int> &r = (v = w);
  long n = (long)v.size();
  r.push_back(2);
  return n;
}
extern "C" long b_string_assign_result() {
  std::string s, t("x");
  std::string &r = (s = t);
  long n = (long)s.size();
  r.push_back('y');
  return n;
}
int main() { return (int)b_assign_result(); }
