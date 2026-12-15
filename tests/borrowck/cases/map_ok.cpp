// std::map, std::set and std::runtime_error through the contracts of scripts/pathb-stdlib.effects.
#include <map>
#include <set>
#include <stdexcept>
#include <string>
struct Error : std::runtime_error {
  explicit Error(const std::string &m) : std::runtime_error(m) {}
};
static long total(const std::map<long, long> &m) { return (long)m.size() + (long)m.count(2); }
static void check(bool ok, const char *what) {
  if (!ok) throw Error(std::string(what));
}
int main() {
  std::map<long, long> m;
  m[1] = 10;
  long *v = &m[2];
  *v += 5;
  std::map<std::string, std::string> names;
  names[std::string("a")] = "b";
  std::set<long> s;
  std::set<long> t(s);
  long r = total(m) + (long)names.count(std::string("a")) + (long)t.count(3);
  m.erase(1);
  check(!m.empty(), "empty map");
  if (r != 4) throw std::runtime_error("wrong count");
  m.clear();
  return m.size() == 0 ? 0 : 1;
}
