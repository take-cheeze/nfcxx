// EXIT: 0
// Library callees of first-party code that had no contract: a locale's copy, std::use_facet of ctype<char> and collate<char>, the ctype facet's
// tolower, toupper, is, widen and narrow (std::tolower(c, loc), std::isalpha(c, loc)), a facet's id, the hash of a string's bytes, an unordered container's rehash
// policy (called by name here: the members of unordered_map that reach it are trusted or refused for other reasons), std::thread::join, assert's failure, std::signbit and the thrower of `new T[n]`.
#include <cassert>
#include <cmath>
#include <functional>
#include <locale>
#include <string>
#include <thread>
#include <unordered_map>
char lower(char c, const std::locale &loc) { return std::tolower(c, loc); }
char upper(char c, const std::locale &loc) { return std::toupper(c, loc); }
bool alpha(char c, const std::locale &loc) { return std::isalpha(c, loc); }
int wide(const std::locale &loc) {
  const std::ctype<char> &ct = std::use_facet<std::ctype<char>>(loc);
  return ct.widen('a') + ct.narrow('b', '?');
}
unsigned long index() { return std::ctype<char>::id._M_id(); }
bool collates(const std::locale &loc) { return &std::use_facet<std::collate<char>>(loc) != nullptr; }
int same(const std::locale &loc) {
  std::locale copy(loc);
  return lower('A', copy) == 'a' ? 1 : 0;
}
unsigned long hashed(const std::string &s) { return std::hash<std::string>()(s); }
int counted(std::unordered_map<int, int> &h, int k) {
  h[k] = 1;
  return (int)h.size();
}
void wait(std::thread &t) { t.join(); }
int positive(int x) {
  assert(x > 0);
  return x;
}
bool negative(double d, float f) { return std::signbit(d) || std::signbit(f); }
int *many(unsigned long n) { return new int[n]; }
unsigned long buckets(unsigned long n) {
  std::__detail::_Prime_rehash_policy p;
  return p._M_next_bkt(n);
}
bool grows(std::__detail::_Prime_rehash_policy &p) { return p._M_need_rehash(8, 8, 1).first; }
int main() {
  std::locale loc;
  std::string s("abc");
  std::unordered_map<int, int> h;
  int *p = many(2);
  p[0] = positive(1);
  int r = lower('A', loc) + upper('a', loc) + (alpha('x', loc) ? 1 : 0) + same(loc) + (hashed(s) == hashed(s) ? 1 : 0) + counted(h, 3) +
          (negative(1.0, 2.0f) ? 1 : 0) + p[0] + (collates(loc) ? 1 : 0) + wide(loc) +
          (index() == index() ? 1 : 0);
  delete[] p;
  std::__detail::_Prime_rehash_policy pol;
  r += (buckets(5) >= 5 ? 1 : 0) + (grows(pol) ? 1 : 0);
  return r - ('a' + 'A' + 'a' + 'b' + 9);
}
