// EXIT: 1
// DIAG: loan-conflict
// insert(pos, p, n) may reallocate: a pointer into the string that is used afterwards conflicts with the write.
#include <string>
static int f() {
  std::string s("hello");
  const char *d = s.c_str();
  s.insert(0, "abc", 3);
  return *d;
}
int main() { return f(); }
