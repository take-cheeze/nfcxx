// A pointer parameter is the caller's storage, possibly a local: converting it to an integer is still refused, so the
// function gets no summary and its caller is refused (an integer carrying a local's address is what the scalar rule
// keeps out of the state).
// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// ALL: 3
#include <cstdint>
std::uint64_t key(const char *a) { return reinterpret_cast<std::uintptr_t>(a); }
int main() {
  char c = 1;
  return key(&c) != 0 ? 0 : 1;
}
