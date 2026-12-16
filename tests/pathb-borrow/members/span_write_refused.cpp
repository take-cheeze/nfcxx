// A loop that writes through its pointer is no span: it gets no summary (a write of an unknown extent has no contract), and
// its caller is refused.
// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// ALL: 3
#include <cstddef>
void zero(char *s, std::size_t n) {
  for (std::size_t i = 0; i < n; ++i) s[i] = 0;
}
int main() {
  char buf[4] = {1, 2, 3, 4};
  zero(buf, 4);
  return buf[0];
}
