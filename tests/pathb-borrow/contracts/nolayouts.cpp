// Structs with members a (borrow-layout ...) record does not describe get none:
// a virtual base. A direct base is a <baseN> field, a union a (union-of ...) field, a bit-field a (bits BIT WIDTH) field,
// and a long double the 16-byte object the IR holds it as.
struct Base { int x; };
struct Der : Base { int y; };
struct Bits { int a : 3; int b; };
union U { int i; float f; };
struct HasU { U u; };
struct Ld { long double x; };
struct VB : virtual Base { int w; };
struct Plain { int z; const Plain *next; };
int main() {
  Der d{};
  Bits b{};
  HasU h{};
  Ld l{};
  VB v{};
  Plain p{};
  return d.y + b.b + h.u.i + (int)l.x + p.z + v.w;
}
