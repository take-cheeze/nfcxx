#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
struct Guard { std::string n; ~Guard() { std::cout << "~" << n; } };
struct Mine : std::runtime_error { using std::runtime_error::runtime_error; };
void thrower(int i) { Guard g{"g"}; if (i) throw Mine("boom " + std::to_string(i)); throw std::vector<int>{1}; }
int main() {
  try { thrower(1); } catch (const std::exception &e) { std::cout << e.what(); }
  try { thrower(0); } catch (...) { try { throw; } catch (std::vector<int> &v) { return (int)v.size(); } }
  return 0;
}
