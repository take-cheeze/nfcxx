// The base's bytes are written before they are read: the program builds and runs.
struct Base { int a; };
struct D : Base { int c; };
int main() {
  D d;
  d.a = 1;
  d.c = 2;
  return d.a + d.c;
}
