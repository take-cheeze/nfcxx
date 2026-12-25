// The other translation unit of opaque_ok.cpp.
struct Node { int v; Node *next; };
int fill(int *out) { *out = 5; return 0; }
void fill_node(Node *n, Node *next) { n->v = 1; n->next = next; }
void repoint(int **p, int *to) { *p = to; }
int *pass(int *p) { return p; }
static int *held;
void keep(int *p) { held = p; }
int kept() { return *held = 9; }
