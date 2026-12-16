// EXIT: 0
// begin() on a list received by value: the pointer is borrowed from the callee's copy of the list (a loan of it), and
// reading through it while the copy lives is checked.
#include <initializer_list>
int first(std::initializer_list<int> xs) { return *xs.begin(); }
int main() { return first({4, 5}) == 4 ? 0 : 1; }
