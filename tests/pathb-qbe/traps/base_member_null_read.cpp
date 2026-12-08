// A read of a base-class member through a null pointer still traps: `(*p).__b_Base.field` reads memory, unlike the
// address `&(*p).__b_Base` of a base conversion (cases/base_null_two_levels.cpp).
struct Obj { int type; };
struct Arr : Obj { int len; };
struct ArrI4 : Arr { int data[1]; };
__attribute__((noinline)) int read_type(ArrI4 *p) { return p->type; }
int main()
{
  ArrI4 a;
  a.type = 3;
  if (read_type(&a) != 3) return 1;
  return read_type(nullptr);
}
