// EXIT: 3
// DIAG: refused: a pointer kept by a call may hold a local address
// A std::vector<int *> built from an initializer_list keeps the pointers in the list: the address of a local would be kept by the
// vector, where nothing follows it. The constructor's contract takes a list of pointers as push_back takes one, each external or
// null (library10/ilist_ptr_ok.cpp), so the call is refused.
#include <vector>
static int f() {
  int x = 1;
  std::vector<int *> v{&x};
  return *v[0];
}
int main() { return f(); }
