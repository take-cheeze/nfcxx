// EXIT: 3
// DIAG: refused: owned returned alias requires a borrowed source
// begin() on a list received by value: its backing array is the caller's temporary, with no place to borrow.
#include <initializer_list>
int first(std::initializer_list<int> xs) { return *xs.begin(); }
