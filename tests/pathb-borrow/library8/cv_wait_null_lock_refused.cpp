// EXIT: 3
// DIAG: refused: unknown pointer provenance
// condition_variable::wait calls the mutex its unique_lock holds: a default-constructed lock holds none (a null dereference), so a lock whose mutex pointer the
// checker cannot show is refused.
#include <condition_variable>
#include <mutex>
int main() {
  std::condition_variable cv;
  std::unique_lock<std::mutex> lk;
  cv.wait(lk);
  return 0;
}
