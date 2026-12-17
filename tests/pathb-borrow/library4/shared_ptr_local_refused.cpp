// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// A shared_ptr takes ownership of its pointer and deletes it with the last owner: a local's address would be deleted, so the
// constructor takes external memory only (as unique_ptr's).
#include <memory>
static int f() {
  int local = 5;
  std::shared_ptr<int> p(&local);
  return *p;
}
int main() { return f(); }
