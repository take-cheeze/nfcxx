// EXIT: 1
// DIAG: use-after-scope
// Copying an exception_ptr that ended (the contract reads the object, so a dead one is a use after its scope).
#include <exception>
static int f() {
  const std::exception_ptr *pp;
  {
    std::exception_ptr e;
    pp = &e;
  }
  std::exception_ptr q = *pp;
  return q == *pp ? 0 : 1;
}
int main() { return f(); }
