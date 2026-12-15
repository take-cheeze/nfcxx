// EXIT: 0
// std::string members beyond the basics: positional compare, find_first_of family, rfind, back/front, insert, erase,
// replace, assign, swap and the numeric conversions.
#include <string>
int main() {
  std::string s("hello world");
  std::string t("lo");
  int r = 0;
  r += s.compare(0, 5, "hello");
  r += s.compare(0, 5, t);
  r += (int)s.find_first_of("ow");
  r += (int)s.find_first_of('o', 1);
  r += (int)s.find_last_of("ow");
  r += (int)s.find_last_of('o');
  r += (int)s.find_first_not_of("he");
  r += (int)s.find_first_not_of('h');
  r += (int)s.find_last_not_of("d");
  r += (int)s.rfind(t, 5);
  r += s.back();
  r += s.front();
  s.insert(0, "x");
  s.insert(0, t);
  s.erase(0, 1);
  s.erase(1);
  s.replace(0, 1, "yy");
  s.replace(0, 1, t);
  s.assign("abc");
  s.assign(t);
  std::string u("zzz");
  s.swap(u);
  r += (int)std::stoi("12");
  r += (int)std::stol(s);
  r += (int)std::stoul("7");
  r += (int)std::stoll("9");
  r += (int)std::stod("1.5");
  std::string n = std::to_string(1.5);
  r += (int)n.size();
  return r == 12345 ? 1 : 0;
}
