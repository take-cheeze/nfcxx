// A test asked twice is one test where nothing was written in between: a call of a function that writes nothing, and a read
// through a pointer. Each pointer here is used only where it holds the address of a living local.
#include <vector>
static bool big(int n) { return n > 3; }
static bool even(const int *p) { return *p % 2 == 0; }

#define SHAPE(name, args, test, again)                                          \
  int name args {                                                               \
    int z = 1;                                                                  \
    int *p = &z;                                                                \
    int r = 0;                                                                  \
    {                                                                           \
      int k = 5;                                                                \
      if (test) p = &k;                                                         \
    }                                                                           \
    if (again) r = *p;                                                          \
    return r;                                                                   \
  }

SHAPE(by_call, (int n), big(n), !big(n))
SHAPE(by_pointee, (const int *q), even(q), !even(q))
SHAPE(by_element, (int i, const bool *have), have[i & 3], !have[i & 3])
SHAPE(by_member, (const std::vector<bool> &have, int i), have[i], !have[i])
SHAPE(by_size, (const std::vector<int> &v), v.empty(), !v.empty())

int main() {
  int three = 3;
  bool flags[4] = {true, false, false, false};
  std::vector<bool> bits{true, false};
  std::vector<int> none;
  return by_call(1) + by_pointee(&three) + by_element(1, flags) + by_member(bits, 1) + by_size({1}) - 5;
}
