// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A program may replace operator new (here in another unit) and delete the object: operator new is may-free.
struct A { int v = 7; int go(); };
int A::go() { auto f = [this]() { return v; }; int* p = new int(1); (void)p; return f(); }
