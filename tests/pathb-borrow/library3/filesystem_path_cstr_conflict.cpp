// EXIT: 1
// DIAG: loan-conflict
// c_str() points into the path's own pathname, so appending a component while the pointer is still used is a loan-conflict.
#include <filesystem>
static int f() {
  std::filesystem::path p("/tmp");
  const char *c = p.c_str();
  p /= "x";
  return c[0];
}
int main() { return f() > 100 ? 1 : 0; }
