// EXIT: 0
// std::mutex, std::lock_guard, std::unique_lock, std::recursive_mutex, std::shared_mutex with std::shared_lock, and std::condition_variable:
// pthread_mutex_lock/unlock (and the rwlock and condition variable calls) take the lock object by address only, and the lock classes'
// own members, which call the mutex through a pointer the checker cannot see into, are described.
#include <condition_variable>
#include <mutex>
#include <shared_mutex>
static std::mutex g_mu;
static int g_n;
static void bump() {
  std::lock_guard<std::mutex> lk(g_mu);
  ++g_n;
}
struct Counter {
  std::mutex mu;
  std::recursive_mutex rmu;
  std::shared_mutex smu;
  std::condition_variable cv;
  int n = 0;
  void inc() {
    std::lock_guard<std::mutex> lk(mu);
    ++n;
    cv.notify_one();
  }
  int get() {
    std::unique_lock<std::mutex> lk(mu);
    int r = n;
    lk.unlock();
    lk.lock();
    return r + n;
  }
  void both() {
    std::lock_guard<std::recursive_mutex> a(rmu);
    std::lock_guard<std::recursive_mutex> b(rmu);
    ++n;
  }
  int read() {
    std::shared_lock<std::shared_mutex> lk(smu);
    return n;
  }
  void write(int v) {
    std::unique_lock<std::shared_mutex> lk(smu);
    n = v;
  }
  void wait_once() {
    std::unique_lock<std::mutex> lk(mu);
    cv.wait(lk);
  }
  void stop() {
    {
      std::lock_guard<std::mutex> lk(mu);
      n = 0;
    }
    cv.notify_all();
  }
};
int main() {
  bump();
  Counter c;
  c.inc();
  c.both();
  c.write(3);
  c.stop();
  return c.get() + c.read() + g_n - 1;
}
