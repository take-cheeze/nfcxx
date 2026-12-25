#include <iostream>
#include <map>
#include <regex>
#include <string>
#include <zlib.h>
#include "n.h"
int main() {
  std::map<std::string, int> m{{"a", 1}, {"b", 2}};
  std::regex r("[ab]+");
  int sum = 0;
  for (auto &[k, v] : m) sum += std::regex_match(k, r) ? v : 100;
  try { fail(sum); } catch (const std::runtime_error &e) { std::cout << e.what() << "\n"; }
  std::cout << (zlibVersion()[0] == ZLIB_VERSION[0]) << " " << __DATE__ << "\n";
}
