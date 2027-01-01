// memcpy returns its destination: returned from a helper, it is the pointer the helper was given.
// (The buffers are array members: a helper that copies a count of bytes to a plain `char *` has no summary, since the caller of
// it checks one `char` there.)
// EXIT: 0
// DIAG: ok:
// ALL: 0
#include <cstring>
struct B { char b[8]; };
char *copy(B *d, const B *s, unsigned long n) { return (char *)memcpy(d->b, s->b, n); }
int main() {
  B b = {{0}};
  B s = {"abc"};
  char *r = copy(&b, &s, 4);
  return r[0] - 'a';
}
