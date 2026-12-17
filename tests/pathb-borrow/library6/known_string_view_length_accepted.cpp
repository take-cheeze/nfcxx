// EXIT: 0
// KNOWN GAP (pre-existing contract of the (pointer, length) constructor, which the view reads of the sixth batch trust): the length is not
// tied to the string's size, so a view longer than its buffer is accepted, and reading it (find) is out of bounds at run time.
#include <string>
#include <string_view>
static int k(std::string &s, long n) {
  std::string_view v(s.data(), n);
  return (int)v.find('z');
}
int main() {
  std::string s(8, 'a');
  return k(s, 8);
}
