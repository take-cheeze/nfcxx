// EXIT: 0
// The backing array is the caller's, so the returned pointer is not a local address: a caller's array that ended is reported there
// (tests/borrowck/cases/dangling_values.cpp, through_call).
#include <initializer_list>
const int *first(std::initializer_list<int> xs) { return xs.begin(); }
