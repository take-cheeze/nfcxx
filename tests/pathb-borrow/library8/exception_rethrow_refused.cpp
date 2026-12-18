// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// std::rethrow_exception of a null exception_ptr (default-constructed, or current_exception() outside a handler) is undefined, and no state says a handle is
// non-null, so the call has no contract.
#include <exception>
static void f() {
  std::exception_ptr e;
  std::rethrow_exception(e);
}
int main() {
  try {
    f();
  } catch (...) {
  }
  return 0;
}
