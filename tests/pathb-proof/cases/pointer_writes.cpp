// A local, a field or a global changed through a reference or a pointer. In pointer_writes.proof every `true_*`
// claim holds and every `false_*` claim does not.
struct P { int a; int b; };

int true_ref() { int x = 1; int &r = x; r = 5; return x; }
int false_ref() { int x = 1; int &r = x; r = 5; return x; }
int true_ptr() { int x = 1; int *p = &x; *p = 5; return x; }
int false_ptr() { int x = 1; int *p = &x; *p = 5; return x; }
int true_member() { P s; s.a = 1; P *q = &s; q->a = 7; return s.a; }
int false_member() { P s; s.a = 1; P *q = &s; q->a = 7; return s.a; }
int true_other_member() { P s; s.a = 1; P &q = s; q.b = 2; return s.a; }
// The pointer points at one of two locals, so nothing is known about either after the write.
int false_either(bool c) { int x = 1; int y = 1; int *p = &y; if (c) p = &x; *p = 5; return x; }
int false_indirect() { int x = 1; int *p = &x; int **pp = &p; **pp = 5; return x; }
// p and q may be the same object.
int false_alias(int *p, int *q) { *p = 1; *q = 2; return *p; }
int true_one_param(int *p) { *p = 1; return *p; }
int false_copy() { P s; s.a = 1; P t; t.a = 2; s = t; return s.a; }
