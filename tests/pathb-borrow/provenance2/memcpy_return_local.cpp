// The result of memcpy into a local array is the array's address: returning it is return-local-address.
// EXIT: 1
// DIAG: return-local-address: b
// ALL: 1
#include <cstring>
char *f() {
  char b[8];
  return (char *)memcpy(b, "abc", 4);
}
int main() { return f()[0]; }
