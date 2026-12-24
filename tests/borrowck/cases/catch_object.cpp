// The address of the exception object, which ends with the handler.
struct P { int x; };
static P *f(int n) { try { if (n) throw P{n}; } catch (P &p) { return &p; } return nullptr; }
struct Q { int x, y; };
static int *member(int n) { try { if (n) { Q q{n, 2}; throw q; } } catch (Q &q) { return &q.y; } return nullptr; }
int main() { return f(1)->x + *member(1); }
