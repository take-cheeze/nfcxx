#include <string>
#include <utility>

unsigned long use_after_move_bad() {
  std::string a = "hello";
  std::string b = std::move(a);
  return a.size();
}

unsigned long use_after_move_reassign_ok() {
  std::string a = "hello";
  std::string b = std::move(a);
  a = "world";
  return a.size();
}
