// tests/profile-ir/run.sh: a C++ program that needs nothing of libstdc++, which --as-needed then leaves out of the link;
// the runtime must still demangle its names (it loads libstdc++'s demangler at exit).
#include <cstdio>
namespace calc {
__attribute__((noinline)) int twice(int x) { return 2 * x; }
}
int main() {
  int s = 0;
  for (int i = 0; i < 5; i++) s += calc::twice(i);
  std::printf("%d\n", s);
  return 0;
}
