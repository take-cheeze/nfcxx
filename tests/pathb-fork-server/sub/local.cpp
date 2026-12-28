#include "local.hpp"
#include <vector>
int main() {
  std::cout << __FILE__ << __BASE_FILE__ << __LINE__ << prefix_object.s << __COUNTER__ << twice(std::string("a"));
  std::vector<PrefixObject> v(LOCAL_VALUE);
  return prefix_twice() + (int)v.size();
}
