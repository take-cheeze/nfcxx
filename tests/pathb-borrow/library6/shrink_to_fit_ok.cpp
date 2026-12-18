// EXIT: 0
#include <vector>
static int f() {
  std::vector<int> v(5);
  v.shrink_to_fit();
  return (int)v.size();
}
int main() { return f(); }
