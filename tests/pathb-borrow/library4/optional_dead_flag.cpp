// EXIT: 1
// DIAG: use-after-scope
// has_value() takes the optional's address (addr): the place must be live, so a pointer to an optional that ended with its scope is
// reported where the flag is read.
#include <optional>
int optional_dead() {
  const std::optional<long> *q;
  {
    std::optional<long> n;
    q = &n;
  }
  return q->has_value() ? 1 : 0;
}
int main() { return 0; }
