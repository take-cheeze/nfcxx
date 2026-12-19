// Must-reject: copying the bytes of a pointer a caller passed (an argument's pointee, a by-value copy) into other memory
// moved a local's address past its scope with no into effect; the copy now carries it with unknown provenance (refused).
// EXIT: 3
// DIAG: refused:
// ALL: 3
#include <utility>
struct S { int *p; };
S g;
void sw(S b){ std::swap(g,b); }
int main(){ { int x=1; sw(S{&x}); } int r=*g.p; return r&0; }
