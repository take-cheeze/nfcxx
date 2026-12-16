// EXIT: 1
// DIAG: uninitialized: buf[0..1]
// read fills at most n bytes (a counted write, a weak update that initializes none): an unzeroed buffer is an error.
#include <fstream>
int main() {
  std::ifstream in("/nonexistent");
  char buf[16];
  in.read(buf, 16);
  return buf[0] == 'x' ? 0 : 1;
}
