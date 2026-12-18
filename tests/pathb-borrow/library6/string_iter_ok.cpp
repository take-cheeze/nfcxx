// EXIT: 0
// std::string::insert(const_iterator, char) at exactly this string's begin() or end() (temporaries of the call): the string is taken exclusively.
#include <string>
static int f() {
  std::string a("12");
  a.insert(a.begin(), 'c');
  a.insert(a.end(), 'd');
  return (int)a.size();
}
int main() { return f(); }
