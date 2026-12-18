// EXIT: 1
// DIAG: inactive-loan
// std::move of a local returns an alias of it: returning the rvalue reference is a dangling reference, as returning the local's address is.
#include <utility>
static int &&f() {
  int x = 1;
  return std::move(x);
}
int main() { return f(); }
