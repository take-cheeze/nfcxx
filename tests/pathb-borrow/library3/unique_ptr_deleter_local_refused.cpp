// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A deleter that holds the address of a local is kept by the unique_ptr, which the checker does not track: the constructor
// that takes the deleter has no contract for a struct that holds a pointer.
#include <memory>
struct Count {
  int *n;
  void operator()(int *p) const {
    ++*n;
    delete p;
  }
};
static int f() {
  int freed = 0;
  std::unique_ptr<int, Count> p(new int(1), Count{&freed});
  return *p;
}
int main() { return f() > 100 ? 1 : 0; }
