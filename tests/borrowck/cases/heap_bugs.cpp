// Uses of heap memory after its release, one in each function (tests/borrowck/run.sh lists what is reported for each).
#include <cstdlib>
#include <memory>
#include <utility>

struct Node { int v; Node *next; };
struct Holder { int *p; };

int use(int n) { int *p = new int(n); delete p; return *p; }
int twice(int n) { int *p = new int(n), *q = p; delete p; delete q; return n; }
int member(int n) { Holder h{new int(n)}; delete h.p; return *h.p; }
int walk(int n) {
  Node *head = new Node{n, new Node{2, nullptr}};
  int s = 0;
  for (Node *p = head; p; p = p->next) { s += p->v; delete p; }
  return s;
}
static void drop(int *p) { delete p; }
int callee(int n) { int *p = new int(n); drop(p); return *p; }
int mallocd(int n) { int *p = static_cast<int *>(std::malloc(4)); if (!p) return 0; *p = n; std::free(p); return *p; }
int moved(int n) { auto a = std::make_unique<int>(n); auto b = std::move(a); return *a + *b; }
int unique_scope(int n) { int *p; { auto a = std::make_unique<int>(n); p = a.get(); } return *p; }
int unique_reset(int n) { auto a = std::make_unique<int>(n); int *p = a.get(); a.reset(); return *p; }
int shared_temp(int n) { int *p = std::make_shared<int>(n).get(); return *p; }
int second_round(int n) { int *p = new int(n); for (int i = 0; i < 2; i++) { n += *p; if (i == 0) delete p; } return n; }
int known_test(int n) { int *p = new int(n); int k = 1; if (k) delete p; return *p; }
int main() { return 0; }
