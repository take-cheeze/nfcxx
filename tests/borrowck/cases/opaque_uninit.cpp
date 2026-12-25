// A local that no unknown callee has the address of is still unset after the call.
int g(int);
int main() {
  int x;
  g(1);
  return x;
}
