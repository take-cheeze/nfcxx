#include <iostream>
#include <string>
#include <vector>
int main() {
  std::vector<std::string> v{"a", "b"};
  for (auto &s : v) std::cout << s << "\n";
  return (int)v.size();
}
