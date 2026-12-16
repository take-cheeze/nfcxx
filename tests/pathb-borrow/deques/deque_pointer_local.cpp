// EXIT: 3
// DIAG: refused: a pointer kept by a call may hold a local address
// A deque of pointers keeps what is pushed: a pointer to a local is refused.
#include <deque>
int main() {
  std::deque<int *> d;
  int x = 1;
  d.push_back(&x);
  return 0;
}
