// EXIT: 1
// DIAG: written_through_pointer: loan-conflict
// DIAG: written_by_call: loan-conflict
// DIAG: narrowed: loan-conflict
// DIAG: wrapped_both: loan-conflict
// DIAG: other_variable: loan-conflict
// DIAG: reassigned_in_loop: loan-conflict
// DIAG: copied_then_changed: loan-conflict
// Indices that look like i and i + 1 but are not provably different elements.
#include <vector>
static int use(int &a, int &b) { return a + b; }
static void bump(unsigned &i) { i = i - 1; }
extern "C" int written_through_pointer(unsigned i) {
  std::vector<int> v(8);
  unsigned *pi = &i;
  int &a = v[i];
  *pi = *pi - 1;
  int &b = v[i + 1];
  return use(a, b);
}
extern "C" int written_by_call(unsigned i) {
  std::vector<int> v(8);
  int &a = v[i];
  bump(i);
  int &b = v[i + 1];
  return use(a, b);
}
extern "C" int narrowed(unsigned i) {
  std::vector<int> v(8);
  int &a = v[(unsigned char)i];
  int &b = v[(unsigned char)(i + 1)];
  return use(a, b);
}
extern "C" int wrapped_both(unsigned i) {
  std::vector<int> v(8);
  int &a = v[(unsigned long)(i + 1)];
  int &b = v[(unsigned long)i + 1];
  return use(a, b);
}
extern "C" int other_variable(unsigned i, unsigned j) {
  std::vector<int> v(8);
  int &a = v[i];
  int &b = v[j + 1];
  return use(a, b);
}
extern "C" int reassigned_in_loop(unsigned i, unsigned n) {
  std::vector<int> v(8);
  int s = 0;
  int *keep = &v[0];
  for (; n > 0; --n) {
    int &a = v[i];
    s += a;
    i = n;
    int &b = v[i + 1];
    *keep = b;
  }
  return s + *keep;
}
extern "C" int copied_then_changed(unsigned i) {
  std::vector<int> v(8);
  unsigned j = i;
  i = i + 1;
  int &a = v[j + 1];
  int &b = v[i];
  return use(a, b);
}
int main() {
  return written_through_pointer(1) + written_by_call(1) + narrowed(1) + wrapped_both(1) + other_variable(1, 2) +
         reassigned_in_loop(1, 2) + copied_then_changed(1);
}
