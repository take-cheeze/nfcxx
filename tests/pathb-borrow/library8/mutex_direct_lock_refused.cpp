// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A program's own `m.lock()` / `m.unlock()` is not described (a double lock, an unlock of a mutex nobody locked and a lock after the mutex was
// destroyed and rebuilt are undefined, and no state says which lock is held); only the RAII guards are.
#include <mutex>
int main() {
  std::mutex m;
  m.lock();
  m.lock();
  return 0;
}
