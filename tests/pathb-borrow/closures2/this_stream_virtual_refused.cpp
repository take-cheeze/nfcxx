// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// ostream << on a user streambuf whose xsputn deletes the object: stream operations are denied.
#include <iostream>
#include <cstdio>
struct A { int v = 7; int go(std::ostream& o); };
int A::go(std::ostream& o) { auto f = [this]() { return v; }; o << "xy"; return f(); }
