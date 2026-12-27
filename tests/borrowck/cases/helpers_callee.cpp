struct Obj { int k; Obj *next; };
struct Pair { int *p; int *q; };
static int cells[2] = {4, 5};
static Obj tail = {2, nullptr}, head = {1, &tail};
Pair mk_pair(int n) { cells[0] = n; return {cells, cells + 1}; }
Obj *global_obj() { return &head; }
