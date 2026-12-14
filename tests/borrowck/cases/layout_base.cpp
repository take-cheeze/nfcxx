// A base class is a field of the derived struct: its bytes are required, so reading an unset base member fails.
struct Base { int a; };
struct D : Base { int c; };
int main() {
  D d;
  d.c = 2;
  return d.a;
}
