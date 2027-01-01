// A string in an array member of a struct argument ends within the struct, which the caller checked: no span is needed. So does a
// copy of the struct's own size.
// EXIT: 0
// DIAG: (call-effects "_Z3lenPK1S" (returns unsigned_long) (nothrow) (noescape) (closed) (args (read (struct "S"))))
// ALL: 0
#include <cstring>
struct S { char name[16]; int k; };
unsigned long len(const S *s) { return strlen(s->name); }
void one(S *d, const S *s) { memcpy(d, s, sizeof(S)); }
int main() {
  S s = {"abc", 1};
  S t;
  one(&t, &s);
  return (int)len(&t) - 3;
}
