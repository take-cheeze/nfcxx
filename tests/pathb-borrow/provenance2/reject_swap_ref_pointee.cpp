// Must-reject: copying the bytes of a pointer a caller passed (an argument's pointee, a by-value copy) into other memory
// moved a local's address past its scope with no into effect; the copy now carries it with unknown provenance (refused).
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct S { int *p; };
void sw2(S &a, S &b){ S t=a; a=b; b=t; }
int main(){ S *h=new S{}; { int x=1; S l{&x}; sw2(*h,l);} int r=*h->p; delete h; return r&0; }
