// Path B: converting a null pointer to a class two levels below the target base gives a null pointer. EDG lowers this
// conversion, whose intermediate base is at offset 0, as `&(*(Mid *)p).__b_Base` (a member of `*p`, not `p->__b_N`
// as in base_null.cpp); that is address arithmetic too and must not trap. dn2cpp's generated code converts a possibly
// null `Dn2CppArrayI4 *` to `Dn2CppObject *` before its null check (ArgumentNullException).
// EXPECT: 7
struct Obj { const void *type; };
struct Arr : Obj { int len; };
struct ArrI4 : Arr { int data[1]; };
struct X { long x; };
struct Deep : X, ArrI4 { long d; };

ArrI4 *g_null;

__attribute__((noinline)) static Obj *up(ArrI4 *p) { return p; }
__attribute__((noinline)) static Obj *up_deep(Deep *p) { return p; }  /* through a second base: offset 8 */

int main()
{
  int r = 0;
  if (up(g_null) == 0) r += 1;
  Deep *none = 0;
  if (up_deep(none) == 0) r += 2;
  ArrI4 a;
  if (up(&a) != static_cast<Obj *>(&a)) return 1;
  Deep d;
  if ((char *)up_deep(&d) - (char *)&d != 8) return 2;
  return r + 4;
}
