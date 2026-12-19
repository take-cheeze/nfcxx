// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// A closure that holds references given to a thread.
#include <functional>
#include <thread>
int main() {
  int x = 1;
  std::thread t([&x] { x++; });
  t.join();
  return x;
}
