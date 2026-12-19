// EXIT: 0
// vector<std::pair<void (*)(void *), void *>>::emplace_back(f, p): the pointers kept are external (a global's address, a function), which the vector may keep.
#include <utility>
#include <vector>
static void drop(void *) {}
static int global;
int main() {
  std::vector<std::pair<void (*)(void *), void *>> v;
  void (*f)(void *) = drop;
  void *p = &global;
  v.emplace_back(f, p);
  return (int)v.size() - 1;
}
