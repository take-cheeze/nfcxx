// A pointer that a map's node holds, returned by a function that locks the large object it is given: the search for its summary does not
// try each byte of the object as what the result points to, which is refused for the lock each time (it took minutes).
#include <cstdint>
#include <map>
#include <string>

struct Table {
  char text[3500];
  int busy = 0;
  std::map<std::string, uint64_t> names;
};

struct Locked {
  Table *t;
  explicit Locked(Table *x) : t(x) { t->busy++; }
  ~Locked() { t->busy--; }
};

const char *name_of(Table *t, void *at) {
  Locked locked(t);
  for (const auto &n : t->names)
    if (n.second == (uint64_t)at) return n.first.c_str();
  return nullptr;
}

int main() {
  static Table t;
  t.names["seven"] = 7;
  const char *n = name_of(&t, (void *)7);
  return n && *n == 's' ? 0 : 1;
}
