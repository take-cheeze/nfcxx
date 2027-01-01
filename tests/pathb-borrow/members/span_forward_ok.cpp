// The wrappers of span_forward_two_refused.cpp with a buffer that is initialized to its end, a literal and a string's characters.
// EXIT: 0
// DIAG: (call-effects "_Z1gPKcm" (returns unsigned_int) (nothrow) (noescape) (closed) (args (span char) (value unsigned_long)))
// ALL: 3
#include <string>
unsigned hash_bytes(const char *s, unsigned long n) {
  unsigned h = 0;
  for (unsigned long i = 0; i < n; i++) h = h * 31 + (unsigned char)s[i];
  return h;
}
unsigned f(const char *s, unsigned long n) { return hash_bytes(s, n); }
unsigned g(const char *s, unsigned long n) { return n == 0 ? 0 : f(s, n) + g(s, n - 1); }
int main() {
  char b[8];
  for (int i = 0; i < 8; i++) b[i] = 1;
  std::string s("abc");
  return g(b, 8) != 0 && g("abc", 3) != 0 && g(s.data(), s.size()) != 0 ? 0 : 1;
}
