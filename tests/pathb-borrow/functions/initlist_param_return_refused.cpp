// EXIT: 3
// DIAG: refused: returning memory that a by-value parameter refers to
// The backing array is the caller's, so the returned pointer is not a local address; the checker does not follow it.
#include <initializer_list>
const int *first(std::initializer_list<int> xs) { return xs.begin(); }
