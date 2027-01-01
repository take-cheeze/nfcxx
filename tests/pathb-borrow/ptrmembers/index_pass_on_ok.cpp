// The moved pointer of an indexed member passed on to a callee that only reads (memcmp).
// EXIT: 0
// DIAG: ok:
// ALL: 0
#include <cstring>
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  bool match(const char *lit, unsigned long k) { return pos + k <= n && memcmp(p + pos, lit, k) == 0; }
};
int main() {
  unsigned char buf[4] = {1, 2, 3, 4};
  Reader r{buf, 4, 0};
  return r.match("\1\2", 2) ? 0 : 1;
}
