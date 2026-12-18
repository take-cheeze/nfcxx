// EXIT: 0
// std::system_category() and generic_category() are static objects of libstdc++; an error_code keeps their address.
#include <cerrno>
#include <system_error>
static std::error_code mk(int e) { return std::error_code(e, std::system_category()); }
static int f(int e) {
  std::error_code a = mk(e);
  std::error_code b(e, std::generic_category());
  return a.value() + (int)(bool)b + (int)(a == b);
}
int main() { return f(errno); }
