// guard.cpp's caller, built by the system's compiler. The thread makes the runtime record a thread in a guard it takes.
#include <cstdio>
#include <thread>

extern "C" int two_statics(void);

int main() {
  std::thread([] {}).join();
  const int got = two_statics();
  std::printf("%s two local statics in a shared library: %d\n", got == 77 ? "ok  " : "FAIL", got);
  return got != 77;
}
