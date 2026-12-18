// EXIT: 0
// std::current_exception() and assignment of an exception_ptr: the handle holds a pointer to a heap exception object. std::rethrow_exception has no
// contract (a null handle is undefined there), see exception_rethrow_refused.cpp.
#include <exception>
#include <utility>
static int f(int n) {
  std::exception_ptr e;
  try {
    if (n > 5) throw n;
  } catch (...) {
    e = std::current_exception();
  }
  std::exception_ptr g;
  g = std::move(e);
  return g ? 1 : 0;
}
int main(int argc, char **) { return f(argc) == 0 ? 0 : 1; }
