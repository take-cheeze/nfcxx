// EXIT: 0
// The class is open (external linkage, not final), but the object is a local variable: its dynamic type is its declared class,
// and a reference or pointer that is only ever bound to it calls that class's override.
struct Animal {
  int legs = 4;
  virtual int speak(int n) { return n; }
  virtual ~Animal() {}
};
struct Dog : Animal {
  int speak(int n) override { return n + legs; }
};
int f() {
  Dog d;
  Animal &a = d;
  Animal *p = &d;
  return a.speak(1) + p->speak(2);
}
int main() { return f() == 11 ? 0 : 1; }
