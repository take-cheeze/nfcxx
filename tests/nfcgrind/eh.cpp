// A C++ program for tests/nfcgrind/run.sh: an exception unwinds three frames, so the shadow stack must drop them.
#include <cstdio>
#include <stdexcept>

__attribute__((noinline)) static int leaf(int n) {
  if (n == 7) throw std::runtime_error("seven");
  return n * 2;
}
__attribute__((noinline)) static int mid(int n) { return leaf(n) + 1; }
__attribute__((noinline)) static int top(int n) { return mid(n) + 1; }

int main() {
  int s = 0, caught = 0;
  for (int i = 0; i < 10; i++) {
    try {
      s += top(i);
    } catch (const std::exception &) {
      caught++;
    }
  }
  std::printf("%d %d\n", s, caught);
  return 0;
}
