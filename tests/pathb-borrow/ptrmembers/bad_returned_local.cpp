// A struct holding a local's address leaves its function: no summary lets that through.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box { int *p; long n; int get() const { return *p; } };
Box make() { int x = 1; return Box{&x, 1}; }
int main() { return make().get(); }
