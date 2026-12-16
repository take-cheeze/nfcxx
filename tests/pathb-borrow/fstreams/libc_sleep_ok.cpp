// EXIT: 0
// nanosleep with a null remainder, usleep, sleep and clock_gettime.
#include <time.h>
#include <unistd.h>
static long now_ns() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000L + ts.tv_nsec;
}
int main() {
  struct timespec req;
  req.tv_sec = 0;
  req.tv_nsec = 1000;
  nanosleep(&req, nullptr);
  usleep(10);
  sleep(0);
  return now_ns() > 0 ? 0 : 1;
}
