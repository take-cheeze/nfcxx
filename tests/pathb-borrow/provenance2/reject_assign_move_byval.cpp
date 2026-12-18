// Must-reject: copying the bytes of a pointer a caller passed (an argument's pointee, a by-value copy) into other memory
// moved a local's address past its scope with no into effect; the copy now carries it with unknown provenance (refused).
// EXIT: 3
// DIAG: refused:
// ALL: 3
#include <utility>
struct S { int *p; };
void mv(S *a, S &&b){ *a=std::move(b); }
int main(){ S *h=new S{}; { int x=1; S l{&x}; mv(h,std::move(l));} int r=*h->p; delete h; return r&0; }
