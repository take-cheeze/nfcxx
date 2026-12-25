// A pointer to a dead local is an error for any callee.
int f(int *);
int main() {
  int *p;
  { int gone = 1; p = &gone; }
  return f(p);
}
