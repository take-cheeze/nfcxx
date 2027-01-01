// Two returned references to one field, both written: the checker rejects it.
struct P { int a; int b; };
int &second(P &p) { return p.b; }
int two() { P p{1,2}; int &x = second(p); int &y = second(p); x = 5; y = 7; return p.b; }
