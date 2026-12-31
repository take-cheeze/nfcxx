// EXIT: 1
// DIAG: main: use-after-scope: t
// join writes the thread object: one whose scope ended is still reported.
#include <thread>
int main() {
  std::thread *p;
  {
    std::thread t;
    p = &t;
  }
  p->join();
  return 0;
}
