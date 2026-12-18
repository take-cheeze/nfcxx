// Four bytes are copied from a member that points to one char.
// EXIT: 3
// DIAG: refused:
// ALL: 3
#include <cstring>
struct S {
  const char *s;
  void cp(char *d) const { memcpy(d, s, 4); }
};
int main() {
  char c = 'x';
  char d[4];
  S s{&c};
  s.cp(d);
  return d[0];
}
