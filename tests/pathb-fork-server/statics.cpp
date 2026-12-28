#include <iostream>
#include <string>
#include <vector>
namespace { std::string hidden = "h"; int counter; }
std::vector<std::string> global{hidden, "g"};
static const char *here = __FILE__;
thread_local std::string per_thread = "t";
template <class T> struct Holder { static inline std::vector<T> items{T{}}; };
struct Reg { Reg() { ++counter; } ~Reg() { std::cout << "bye"; } } reg;
const std::string &once() { static const std::string s = global[0] + global[1]; return s; }
int main() {
  std::cout << once() << here << per_thread << __LINE__;
  return (int)Holder<int>::items.size() + counter;
}
