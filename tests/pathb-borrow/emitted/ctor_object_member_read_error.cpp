// A member of an object with a destructor that is read before it is written is an error where its constructor (all
// members written) leaves it initialized: here a plain local object whose member is read uninitialized.
// EXIT: 1
// DIAG: uninitialized
// ALL: 1
struct Q { int a; int b; };
int make() {
  Q q;
  q.a = 1;
  return q.b;
}
int main() { return make(); }
