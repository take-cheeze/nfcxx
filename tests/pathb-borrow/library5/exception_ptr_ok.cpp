// EXIT: 0
// std::exception_ptr's copy constructor and destructor call _M_addref and _M_release (libsupc++): they read the exception_ptr and change
// the count of the heap exception object.
#include <exception>
static int f() {
  std::exception_ptr p;
  std::exception_ptr q = p;
  return q == p ? 0 : 1;
}
int main() { return f(); }
