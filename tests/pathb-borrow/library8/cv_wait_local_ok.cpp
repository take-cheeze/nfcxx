// EXIT: 0
// The same with a mutex and a condition variable of the frame.
#include <condition_variable>
#include <mutex>
int main(int argc, char **) {
  std::mutex m;
  std::condition_variable cv;
  std::unique_lock<std::mutex> lk(m);
  if (argc > 5) cv.wait(lk);
  return 0;
}
