// EXIT: 0
// DIAG: ok: local lifetime checks passed
// (push_all keeps its parameter in a vector, so its callers would need a summary that says so: it is only checked.)
// A vector of pointers keeps what is pushed: external pointers (a parameter's, a new expression's) and null are accepted.
#include <vector>
struct GCObject { int v; };
void push_all(std::vector<GCObject *> &out, GCObject *p, const char *name) {
  out.push_back(p);
  out.push_back(new GCObject{1});
  out.push_back(nullptr);
  out.emplace_back(p);
  std::vector<const char *> names;
  names.push_back(name);
  names.emplace_back(name);
}
int main() {
  std::vector<GCObject *> v;
  GCObject *h = new GCObject{2};
  v.push_back(h);
  v.push_back(nullptr);
  return v.size() == 2 ? 0 : 1;
}
