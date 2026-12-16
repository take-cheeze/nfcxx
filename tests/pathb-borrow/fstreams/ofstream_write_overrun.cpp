// EXIT: 3
// DIAG: refused: local access is outside its storage range
// write reads exactly n bytes of its buffer: a count past the array is refused.
#include <fstream>
int main() {
  std::ofstream o("/nonexistent/x");
  char buf[16] = {0};
  o.write(buf, 64);
  return 0;
}
