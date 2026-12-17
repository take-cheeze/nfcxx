// EXIT: 0
// std::string::insert(const_iterator, char), erase(const_iterator) and erase(first, last): the string is taken exclusively.
#include <string>
static int f() {
  std::string a("12");
  a.insert(a.begin(), 'c');
  a.erase(a.begin());
  a.erase(a.begin() + 1, a.end());
  a.erase(a.end() - 1);
  return (int)a.size();
}
int main() { return f(); }
