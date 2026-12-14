// EXIT: 3
// DIAG: variadic pointer argument may name local storage
// Limit: a pointer loaded from a global has unknown provenance to the checker, though no local address can be stored
// there (the escape rule). Refused until loads through external memory are recorded as external.
#include <stdio.h>
static const char *msg = "hi";
int main() {
  printf("%s\n", msg);
  return 0;
}
