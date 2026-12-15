// std::vector<int> and std::unique_ptr through the system-effects templates of scripts/pathb-containers.effects.
#include <memory>
#include <vector>
struct Node { int v; };
static int sum(const std::vector<int> &xs) {
  int s = 0;
  for (unsigned long i = 0; i < xs.size(); i++) s += xs[i];
  return s;
}
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  xs.push_back(2);
  xs[0] = 3;
  std::unique_ptr<Node> n(new Node{4});
  n->v += 1;
  return sum(xs) + n->v == 10 ? 0 : 1;
}
