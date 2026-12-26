// EXPECT: 0
// Exceptions through code compiled in process (tests/pathb-jit/cases.sh): thrown from IL code and from libstdc++, through
// frames that keep values in callee-saved registers (the unwinder restores them from the code's .eh_frame), with
// destructors on the way, catches by type, catch (...) and rethrow, a function-try in a loop, and noexcept.
#include <stdexcept>
#include <string>

struct D {
  int *c;
  ~D() { ++*c; }
};

__attribute__((noinline)) int thrower(int x) {
  if (x > 3)
    throw std::runtime_error("x");
  return x;
}

__attribute__((noinline)) long mid(int x, long a, long b, long c, long d, long e, long f) {
  long s = a * 3 + b, t = c * 5 + d, u = e * 7 + f;
  int r = thrower(x);
  return s + t + u + r + a + b + c + d + e + f;
}

__attribute__((noinline)) long outer(int x, int *dtors) {
  long k1 = x * 11, k2 = x * 13, k3 = x * 17, k4 = x * 19, k5 = x * 23;
  D d{dtors};
  long r = mid(x, k1, k2, k3, k4, k5, 1);
  return r + k1 + k2 + k3 + k4 + k5;
}

__attribute__((noinline)) int count_catch(int n) {
  int caught = 0;
  for (int i = 0; i < n; i++) {
    try {
      thrower(i);
    } catch (...) {
      caught++;
    }
  }
  return caught;
}

__attribute__((noinline)) int safe() noexcept { return 7; }

int main() {
  int bad = 0, dtors = 0;
  long v1 = 100, v2 = 200, v3 = 300, v4 = 400, v5 = 500;
  long sum = 0;
  for (int i = 0; i < 8; i++) {
    try {
      sum += outer(i, &dtors);
      if (i > 3)
        bad |= 1;
    } catch (const std::runtime_error &e) {
      if (i <= 3)
        bad |= 2;
      if (std::string(e.what()) != "x")
        bad |= 4;
    }
    if (v1 + v2 + v3 + v4 + v5 != 1500 + (i * 2))
      bad |= 8;
    v1 += 3;
    v2 -= 1;
  }
  if (dtors != 8)
    bad |= 16;
  try {
    try {
      thrower(9);
    } catch (...) {
      throw;
    }
  } catch (std::exception &) {
  } catch (...) {
    bad |= 32;
  }
  try {
    (void)std::stoi("zz");
    bad |= 64;
  } catch (std::invalid_argument &) {
  }
  if (count_catch(10) != 6)
    bad |= 128;
  if (safe() != 7 || sum == 0)
    bad |= 256;
  return bad;
}
