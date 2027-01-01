// The helper's result is its first argument, so a result kept past the buffer's scope is an inactive loan (the returned alias of the buffer ended with it).
// (The buffers are array members: a helper that copies a count of bytes to a plain `char *` has no summary, since the caller of
// it checks one `char` there.)
// EXIT: 1
// DIAG: inactive-loan: &_Z4copyP1BPKS_m#1
// ALL: 1
#include <cstring>
struct B { char b[8]; };
char *copy(B *d, const B *s, unsigned long n) { return (char *)memcpy(d->b, s->b, n); }
int bad() {
  char *r;
  {
    B b = {{0}};
    B s = {"abc"};
    r = copy(&b, &s, 4);
  }
  return r[0];
}
int main() { return bad(); }
