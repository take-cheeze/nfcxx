// EXIT: 0
// std::current_exception(), assignment of an exception_ptr and std::rethrow_exception: the handle holds a pointer to a heap exception object.
#include <exception>
#include <utility>
static void rethrow_if(std::exception_ptr e) {
  if (e) std::rethrow_exception(e);
}
static int f(int n) {
  std::exception_ptr e;
  try {
    if (n > 5) throw n;
  } catch (...) {
    e = std::current_exception();
  }
  std::exception_ptr g;
  g = std::move(e);
  try {
    rethrow_if(g);
  } catch (int v) {
    return v;
  }
  return 0;
}
int main(int argc, char **) { return f(argc) == 0 ? 0 : 1; }
