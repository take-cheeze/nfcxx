// EXIT: 3
// DIAG: a function that holds a closure over this
// FLAGS: -isystem tests/pathb-borrow/closures2/sysh_iso
// The same function in a -isystem (vendored) directory: no compiler directory, so no library.
#include <gnu_find_iso.h>
int A::go(int k) { auto f = [this] { return v; }; int r = __gnu_cxx::find(k); return r + f(); }
