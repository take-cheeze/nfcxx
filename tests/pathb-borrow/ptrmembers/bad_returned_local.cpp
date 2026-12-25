// A struct holding a local's address leaves its function.
// EXIT: 1
// DIAG: return-local-address: x
// ALL: 1
struct Box { int *p; long n; int get() const { return *p; } };
Box make() { int x = 1; return Box{&x, 1}; }
int main() { return make().get(); }
