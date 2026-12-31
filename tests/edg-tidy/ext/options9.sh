# CheckOptions against clang-tidy 23: the expected lines and fixed text are its own.
mkdir -p "$TMP/options9/src"
options9_case() {
  local label="$1" check="$2" file="$3" std="$4" options="$5" extra="$6" fix="$7" got want dir
  want="$(cat)"
  dir="$TMP/options9/run"
  rm -rf "${dir:?}"; mkdir -p "$dir"; cp -r "$TMP/options9/src/." "$dir/"
  got="$("$BIN" --checks="-*,$check" --config="{CheckOptions: {$options}}" --semantic ${fix:+--fix} "$dir/$file" -- -std="$std" $extra -I"$dir" 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^$dir/##;s/ \[[^ ]*\]$//" | LC_ALL=C sort)" || true
  if [ -n "$fix" ]; then got="$got
--- fixed
$(cat "$dir/$file")"; fi
  assert_eq "options9 $label" "$got" "$want"
}
cat > "$TMP/options9/src/find.cc" <<'XEOF'
#include <string>
#include <vector>
namespace absl { bool StartsWith(const std::string &, const std::string &); bool StrContains(const std::string &, const std::string &); bool StrContains(const std::string &, char); }
struct D : std::string { bool g() { return find("x") == 0; } };
struct W { std::string s; std::vector<std::string> v; std::string get(); };
void f(std::string s, std::string *p, D d, W w, W *q, const char *c, std::wstring ws) {
  if (0 == s.find("a")) {}
  if (std::string::npos != s.find('b')) {}
  if (p->find("c") == 0 || d.find("c") == 0) {}
  if (w.s.find(s) == 0) {}
  if (q->v[1].find(c, 0) != 0) {}
  if (w.get().find(w.s + "d") == std::string::npos) {}
  if ((*p).find(("e")) == 0u) {}
  if ((s.find("p")) == 0) {}
  bool b = !(s.find("n") == 0) && s.find("o") == 0;
  if (s.find("abc", 0, 3) == std::string::npos) {}
  if ((s + "x").rfind(s.substr(1), 0) == 0) {}
  if (ws.find(L'a') == std::wstring::npos) {}
  if (s.find("z", 0) == std::string::npos) {}
}
XEOF
cat > "$TMP/options9/src/str.cc" <<'XEOF'
namespace my { struct Str { static const int npos = -1; int find(const char*, int = 0) const; };
  template<class T> struct TS { static const int npos=-1; int find(T, int=0) const; }; }
namespace absl { bool StartsWith(const my::Str &, const char *); bool StrContains(const my::Str &, const char *); }
void f(my::Str m, my::TS<char> t) {
  if (m.find("a") == 0) {}
  if (m.find("a") != my::Str::npos) {}
  if (t.find('a') == 0) {}
  if (t.find('a') == my::TS<char>::npos) {}
}
XEOF
mkdir -p "$TMP/options9/src/absl/strings"
cat > "$TMP/options9/src/absl/strings/match.h" <<'XEOF'

XEOF
cat > "$TMP/options9/src/cmp.cc" <<'XEOF'
bool f(int a, unsigned b, int c, long d, unsigned short us) {
  bool r = a < b;
  r |= static_cast<unsigned>(a) == b;
  r |= (unsigned)a == b || unsigned(a) == b;
  r |= static_cast<int>(b) == a;
  r |= static_cast<unsigned>(a) < 5u;
  r |= static_cast<unsigned>(a) == static_cast<unsigned>(c);
  r |= static_cast<unsigned long>(d) > b;
  r |= static_cast<unsigned>(us) == b || a < static_cast<unsigned>(c);
  return r || static_cast<int>(b) == c;
}
XEOF
cat > "$TMP/options9/src/strict.cc" <<'XEOF'
#include <cstdio>
#include <cstddef>
#include <cstdint>
enum E { A };
typedef unsigned U;
void f(int i, unsigned u, long l, unsigned long ul, short sh, unsigned short us, signed char sc, unsigned char uc, char c, bool b, size_t z, ptrdiff_t pt, int32_t i32, uint64_t u64, U w, long long ll, E e) {
  printf("%u %d\n", i, u);
  printf("%lu %ld %llu\n", l, ul, ll);
  printf("%u %u %u %u %u %u\n", sh, us, sc, uc, c, b);
  printf("%d %d %d %d %d %d\n", sh, us, sc, uc, c, b);
  printf("%d %u %d %u %d %u\n", z, pt, i32, i32, u64, w);
  printf("%x %o %X %i\n", i, i, i, u);
  printf("%u %d %c\n", e, e, i);
}
XEOF
cat > "$TMP/options9/src/print.cc" <<'XEOF'
#include <cstdio>
#include <string>
void f(const char* n, std::string s) {
  printf("hi %s %d\n", n, 1);
  fprintf(stderr, "%5.2f %s", 1.0, s.c_str());
  std::printf("x");
  int r = printf("y\n");
  printf("%*d|%c|%x\n", 3, 4, 'a', 5u);
}
XEOF
cat > "$TMP/options9/src/my.h" <<'XEOF'

XEOF
cat > "$TMP/options9/src/format.cc" <<'XEOF'
#include <string>
#include <cstddef>
namespace absl { std::string StrFormat(const char*, ...); }
namespace my { std::string fmt(const char*, ...); std::string fmt2(int, const char*, ...); }
std::string f(const char* n, std::string s, int i, unsigned u, const unsigned char* p) {
  auto a = absl::StrFormat("hi %s %d\n", n, 1);
  auto b = absl::StrFormat("%s|%5.2f|{}", s.c_str(), 1.0);
  auto c = absl::StrFormat("plain");
  auto d = absl::StrFormat("%u %d %s %p", i, u, p, p);
  auto e = my::fmt("%c %-4d %+d", 65, i, i);
  return absl::StrFormat("%*d", 3, i);
}
XEOF
cat > "$TMP/options9/src/autoptr.cc" <<'XEOF'
#include <memory>
struct S { std::auto_ptr<int> p; S(std::auto_ptr<int> q) : p(q) {} };
std::auto_ptr<int> make();
void g(std::auto_ptr<int>);
void f(std::auto_ptr<int> a, S *s) { std::auto_ptr<int> b = a; b = a; g(b); std::auto_ptr<int> c(b); g(make()); c = make(); b = s->p; g(std::auto_ptr<int>(new int)); std::auto_ptr<int> d(new int); d = std::auto_ptr<int>(); }
std::auto_ptr<int> h(std::auto_ptr<int> x) { return x; }
XEOF
cat > "$TMP/options9/src/shuffle.cc" <<'XEOF'
#include <algorithm>
#include <vector>
#include <cstdlib>
int rng(int n);
void f(std::vector<int> v, int *a) {
  std::random_shuffle(v.begin(), v.end());
  std::random_shuffle(a, a + 3, rng);
}
XEOF
cat > "$TMP/options9/src/release.cc" <<'XEOF'
#include <memory>
struct S { std::unique_ptr<int> p; std::unique_ptr<int> get(); };
void f(std::unique_ptr<int>& a, std::unique_ptr<int>& b, S *s, S t, std::unique_ptr<int>* pp) {
  a.reset(b.release());
  s->p.reset(t.p.release());
  pp->reset(a.release());
  a.reset(pp->release());
  a.reset(t.get().release());
}
XEOF
cat > "$TMP/options9/src/index.cc" <<'XEOF'
#include <array>
void f(int i, int *p) {
  int a[10]; int m[2][3];
  a[i] = 1; a[i + 1] += a[i]; m[i][i] = 2; p[i] = 3;
  std::array<int,3> b; b[i] = 2;
}
XEOF
cat > "$TMP/options9/src/array.cc" <<'XEOF'
#include <array>
void f(int i, std::array<int,3> &b, const std::array<int,3> c) {
  constexpr int k = 1;
  b[i] = c[i + 1] + b[0] + c[k];
}
XEOF
cat > "$TMP/options9/src/numbers.cc" <<'XEOF'
#include <cmath>
#include <vector>
double f(double x, float y) {
  double a = 3.14159265 + x;
  float b = 3.14159265f * y;
  a += 1 / std::sqrt(2) + std::sqrt(3) + std::log(2) + std::exp(1);
  a += 1 / std::sqrt(3) + 2.718281828L;
  return a + b + ::sqrt(2.0);
}
XEOF
cat > "$TMP/options9/src/member.cc" <<'XEOF'
enum E { A };
struct T { int x; E e; char c; bool b; int *p; float f; double d; unsigned u; long long ll; wchar_t w; char16_t c16; long l; unsigned long long ull; signed char sc; unsigned char uc; T() {} };
struct U { int x, y; int z; U(); };
U::U() : z(1) {}
struct V { int x; int a[3]; unsigned short us : 3; V(int) {} };
#include <stddef.h>
#include <stdint.h>
struct W { size_t n; uint32_t k; long double ld; struct X *x; void (*fp)(int); W(); };
W::W() {}
struct Y { int a; double b; };
void h() { Y y; int z; }
struct Z { int a; bool b; virtual void v(); };
void i() { Z z; }
XEOF
cat > "$TMP/options9/src/bind.cc" <<'XEOF'
#include <functional>
int g(int a,int b);
void k(){
  auto d = std::bind(g, std::placeholders::_1, std::placeholders::_2);
  auto e = std::bind(g, std::placeholders::_2, std::placeholders::_1);
}
XEOF
cat > "$TMP/options9/src/casts.cc" <<'XEOF'
#include <vector>
int h();
void g(int a, unsigned b, std::vector<int> v, int c) {
  bool r;
  r = static_cast<int>(v.size()) > b;
  r = static_cast<int>(v.size()) > c;
  r = static_cast<int>(b) == h();
  r = static_cast<unsigned>(h()) == b;
  r = static_cast<unsigned>(h()) == c;
  r = static_cast<long>(b) == c;
  r = static_cast<unsigned long>(a) == v.size();
}
XEOF
options9_case "startswith" abseil-string-find-startswith find.cc c++17 "" "" "1" <<'XEOF'
find.cc:10:7: warning: use absl::StartsWith instead of find() == 0
find.cc:11:7: warning: use !absl::StartsWith instead of find() != 0
find.cc:13:7: warning: use absl::StartsWith instead of find() == 0
find.cc:14:7: warning: use absl::StartsWith instead of find() == 0
find.cc:15:14: warning: use absl::StartsWith instead of find() == 0
find.cc:15:35: warning: use absl::StartsWith instead of find() == 0
find.cc:17:7: warning: use absl::StartsWith instead of rfind() == 0
find.cc:7:7: warning: use absl::StartsWith instead of find() == 0
--- fixed
#include <string>
#include <vector>

#include "absl/strings/match.h"
namespace absl { bool StartsWith(const std::string &, const std::string &); bool StrContains(const std::string &, const std::string &); bool StrContains(const std::string &, char); }
struct D : std::string { bool g() { return find("x") == 0; } };
struct W { std::string s; std::vector<std::string> v; std::string get(); };
void f(std::string s, std::string *p, D d, W w, W *q, const char *c, std::wstring ws) {
  if (absl::StartsWith(s, "a")) {}
  if (std::string::npos != s.find('b')) {}
  if (p->find("c") == 0 || d.find("c") == 0) {}
  if (absl::StartsWith(w.s, s)) {}
  if (!absl::StartsWith(q->v[1], c)) {}
  if (w.get().find(w.s + "d") == std::string::npos) {}
  if (absl::StartsWith((*p), "e")) {}
  if (absl::StartsWith(s, "p")) {}
  bool b = !(absl::StartsWith(s, "n")) && absl::StartsWith(s, "o");
  if (s.find("abc", 0, 3) == std::string::npos) {}
  if (absl::StartsWith((s + "x"), s.substr(1))) {}
  if (ws.find(L'a') == std::wstring::npos) {}
  if (s.find("z", 0) == std::string::npos) {}
}
XEOF
options9_case "startswith google header" abseil-string-find-startswith find.cc c++17 "abseil-string-find-startswith.IncludeStyle: google, abseil-string-find-startswith.AbseilStringsMatchHeader: 'absl/strings/match.h'" "" "1" <<'XEOF'
find.cc:10:7: warning: use absl::StartsWith instead of find() == 0
find.cc:11:7: warning: use !absl::StartsWith instead of find() != 0
find.cc:13:7: warning: use absl::StartsWith instead of find() == 0
find.cc:14:7: warning: use absl::StartsWith instead of find() == 0
find.cc:15:14: warning: use absl::StartsWith instead of find() == 0
find.cc:15:35: warning: use absl::StartsWith instead of find() == 0
find.cc:17:7: warning: use absl::StartsWith instead of rfind() == 0
find.cc:7:7: warning: use absl::StartsWith instead of find() == 0
--- fixed
#include <string>
#include <vector>

#include "absl/strings/match.h"
namespace absl { bool StartsWith(const std::string &, const std::string &); bool StrContains(const std::string &, const std::string &); bool StrContains(const std::string &, char); }
struct D : std::string { bool g() { return find("x") == 0; } };
struct W { std::string s; std::vector<std::string> v; std::string get(); };
void f(std::string s, std::string *p, D d, W w, W *q, const char *c, std::wstring ws) {
  if (absl::StartsWith(s, "a")) {}
  if (std::string::npos != s.find('b')) {}
  if (p->find("c") == 0 || d.find("c") == 0) {}
  if (absl::StartsWith(w.s, s)) {}
  if (!absl::StartsWith(q->v[1], c)) {}
  if (w.get().find(w.s + "d") == std::string::npos) {}
  if (absl::StartsWith((*p), "e")) {}
  if (absl::StartsWith(s, "p")) {}
  bool b = !(absl::StartsWith(s, "n")) && absl::StartsWith(s, "o");
  if (s.find("abc", 0, 3) == std::string::npos) {}
  if (absl::StartsWith((s + "x"), s.substr(1))) {}
  if (ws.find(L'a') == std::wstring::npos) {}
  if (s.find("z", 0) == std::string::npos) {}
}
XEOF
options9_case "startswith classes" abseil-string-find-startswith str.cc c++17 "abseil-string-find-startswith.StringLikeClasses: 'my::Str;TS'" "" "" <<'XEOF'
str.cc:5:7: warning: use absl::StartsWith instead of find() == 0
str.cc:7:7: warning: use absl::StartsWith instead of find() == 0
XEOF
options9_case "contains" abseil-string-find-str-contains find.cc c++17 "" "" "1" <<'XEOF'
find.cc:19:7: warning: use !absl::StrContains instead of find() == npos
find.cc:8:7: warning: use absl::StrContains instead of find() != npos
--- fixed
#include <string>
#include <vector>

#include "absl/strings/match.h"
namespace absl { bool StartsWith(const std::string &, const std::string &); bool StrContains(const std::string &, const std::string &); bool StrContains(const std::string &, char); }
struct D : std::string { bool g() { return find("x") == 0; } };
struct W { std::string s; std::vector<std::string> v; std::string get(); };
void f(std::string s, std::string *p, D d, W w, W *q, const char *c, std::wstring ws) {
  if (0 == s.find("a")) {}
  if (absl::StrContains(s, 'b')) {}
  if (p->find("c") == 0 || d.find("c") == 0) {}
  if (w.s.find(s) == 0) {}
  if (q->v[1].find(c, 0) != 0) {}
  if (w.get().find(w.s + "d") == std::string::npos) {}
  if ((*p).find(("e")) == 0u) {}
  if ((s.find("p")) == 0) {}
  bool b = !(s.find("n") == 0) && s.find("o") == 0;
  if (s.find("abc", 0, 3) == std::string::npos) {}
  if ((s + "x").rfind(s.substr(1), 0) == 0) {}
  if (ws.find(L'a') == std::wstring::npos) {}
  if (!absl::StrContains(s, "z")) {}
}
XEOF
options9_case "contains google header" abseil-string-find-str-contains find.cc c++17 "abseil-string-find-str-contains.IncludeStyle: google, abseil-string-find-str-contains.AbseilStringsMatchHeader: 'absl/strings/match.h'" "" "1" <<'XEOF'
find.cc:19:7: warning: use !absl::StrContains instead of find() == npos
find.cc:8:7: warning: use absl::StrContains instead of find() != npos
--- fixed
#include <string>
#include <vector>

#include "absl/strings/match.h"
namespace absl { bool StartsWith(const std::string &, const std::string &); bool StrContains(const std::string &, const std::string &); bool StrContains(const std::string &, char); }
struct D : std::string { bool g() { return find("x") == 0; } };
struct W { std::string s; std::vector<std::string> v; std::string get(); };
void f(std::string s, std::string *p, D d, W w, W *q, const char *c, std::wstring ws) {
  if (0 == s.find("a")) {}
  if (absl::StrContains(s, 'b')) {}
  if (p->find("c") == 0 || d.find("c") == 0) {}
  if (w.s.find(s) == 0) {}
  if (q->v[1].find(c, 0) != 0) {}
  if (w.get().find(w.s + "d") == std::string::npos) {}
  if ((*p).find(("e")) == 0u) {}
  if ((s.find("p")) == 0) {}
  bool b = !(s.find("n") == 0) && s.find("o") == 0;
  if (s.find("abc", 0, 3) == std::string::npos) {}
  if ((s + "x").rfind(s.substr(1), 0) == 0) {}
  if (ws.find(L'a') == std::wstring::npos) {}
  if (!absl::StrContains(s, "z")) {}
}
XEOF
options9_case "contains classes" abseil-string-find-str-contains str.cc c++17 "abseil-string-find-str-contains.StringLikeClasses: 'my::Str;TS'" "" "" <<'XEOF'
str.cc:6:7: warning: use absl::StrContains instead of find() != npos
str.cc:8:7: warning: use !absl::StrContains instead of find() == npos
XEOF
options9_case "startswith c++20" abseil-string-find-startswith find.cc c++20 "" "" "" <<'XEOF'

XEOF
options9_case "sign casts" modernize-use-integer-sign-comparison cmp.cc c++20 "" "" "1" <<'XEOF'
cmp.cc:10:15: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:2:12: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:3:8: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:4:28: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:4:8: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:5:8: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:8:8: warning: comparison between 'signed' and 'unsigned' integers
--- fixed
#include <utility>

bool f(int a, unsigned b, int c, long d, unsigned short us) {
  bool r = std::cmp_less(a , b);
  r |= std::cmp_equal(a, b);
  r |= std::cmp_equal(a, b) || std::cmp_equal(a, b);
  r |= std::cmp_equal(b, a);
  r |= static_cast<unsigned>(a) < 5u;
  r |= static_cast<unsigned>(a) == static_cast<unsigned>(c);
  r |= std::cmp_greater(d, b);
  r |= static_cast<unsigned>(us) == b || a < static_cast<unsigned>(c);
  return r || std::cmp_equal(b, c);
}
XEOF
options9_case "sign Qt c++17" modernize-use-integer-sign-comparison cmp.cc c++17 "modernize-use-integer-sign-comparison.EnableQtSupport: true" "" "1" <<'XEOF'
cmp.cc:10:15: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:2:12: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:3:8: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:4:28: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:4:8: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:5:8: warning: comparison between 'signed' and 'unsigned' integers
cmp.cc:8:8: warning: comparison between 'signed' and 'unsigned' integers
--- fixed
#include <QtCore/q20utility.h>

bool f(int a, unsigned b, int c, long d, unsigned short us) {
  bool r = q20::cmp_less(a , b);
  r |= q20::cmp_equal(a, b);
  r |= q20::cmp_equal(a, b) || q20::cmp_equal(a, b);
  r |= q20::cmp_equal(b, a);
  r |= static_cast<unsigned>(a) < 5u;
  r |= static_cast<unsigned>(a) == static_cast<unsigned>(c);
  r |= q20::cmp_greater(d, b);
  r |= static_cast<unsigned>(us) == b || a < static_cast<unsigned>(c);
  return r || q20::cmp_equal(b, c);
}
XEOF
options9_case "sign no Qt c++17" modernize-use-integer-sign-comparison cmp.cc c++17 "" "" "" <<'XEOF'

XEOF
options9_case "print strict" modernize-use-std-print strict.cc c++23 "modernize-use-std-print.StrictMode: true" "" "1" <<'XEOF'
strict.cc:10:3: warning: use 'std::println' instead of 'printf'
strict.cc:11:3: warning: use 'std::println' instead of 'printf'
strict.cc:12:3: warning: use 'std::println' instead of 'printf'
strict.cc:13:3: warning: use 'std::println' instead of 'printf'
strict.cc:7:3: warning: use 'std::println' instead of 'printf'
strict.cc:8:3: warning: use 'std::println' instead of 'printf'
strict.cc:9:3: warning: use 'std::println' instead of 'printf'
--- fixed
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <print>
enum E { A };
typedef unsigned U;
void f(int i, unsigned u, long l, unsigned long ul, short sh, unsigned short us, signed char sc, unsigned char uc, char c, bool b, size_t z, ptrdiff_t pt, int32_t i32, uint64_t u64, U w, long long ll, E e) {
  std::println("{} {}", static_cast<unsigned int>(i), static_cast<int>(u));
  std::println("{} {} {}", static_cast<unsigned long>(l), static_cast<long>(ul), static_cast<unsigned long long>(ll));
  std::println("{} {} {} {} {} {:d}", static_cast<unsigned short>(sh), us, static_cast<unsigned char>(sc), uc, static_cast<unsigned char>(c), b);
  std::println("{} {} {} {} {} {:d}", sh, static_cast<short>(us), sc, static_cast<signed char>(uc), static_cast<signed char>(c), b);
  std::println("{} {} {} {} {} {}", static_cast<ssize_t>(z), static_cast<size_t>(pt), i32, static_cast<uint32_t>(i32), static_cast<int64_t>(u64), w);
  std::println("{:x} {:o} {:X} {}", i, i, i, static_cast<int>(u));
  std::println("{} {} {:c}", static_cast<unsigned int>(e), static_cast<int>(e), i);
}
XEOF
options9_case "print header" modernize-use-std-print print.cc c++23 "modernize-use-std-print.PrintHeader: 'my.h', modernize-use-std-print.IncludeStyle: google" "" "1" <<'XEOF'
print.cc:4:3: warning: use 'std::println' instead of 'printf'
print.cc:5:3: warning: use 'std::print' instead of 'fprintf'
print.cc:6:3: warning: use 'std::print' instead of 'printf'
print.cc:8:3: warning: use 'std::println' instead of 'printf'
--- fixed
#include <cstdio>
#include <string>

#include "my.h"
void f(const char* n, std::string s) {
  std::println("hi {} {}", n, 1);
  std::print(stderr, "{:5.2f} {}", 1.0, s);
  std::print("x");
  int r = printf("y\n");
  std::println("{:{}}|{}|{:x}", 4, 3, 'a', 5u);
}
XEOF
options9_case "format" modernize-use-std-format format.cc c++20 "" "" "1" <<'XEOF'
format.cc:11:10: warning: use 'std::format' instead of 'StrFormat'
format.cc:6:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:7:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:8:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:9:12: warning: use 'std::format' instead of 'StrFormat'
--- fixed
#include <format>
#include <string>
#include <cstddef>
namespace absl { std::string StrFormat(const char*, ...); }
namespace my { std::string fmt(const char*, ...); std::string fmt2(int, const char*, ...); }
std::string f(const char* n, std::string s, int i, unsigned u, const unsigned char* p) {
  auto a = std::format("hi {} {}\n", n, 1);
  auto b = std::format("{}|{:5.2f}|{{}}", s, 1.0);
  auto c = std::format("plain");
  auto d = std::format("{} {} {} {}", i, u, reinterpret_cast<const char *>(p), static_cast<const void *>(p));
  auto e = my::fmt("%c %-4d %+d", 65, i, i);
  return std::format("{:{}}", i, 3);
}
XEOF
options9_case "format strict" modernize-use-std-format format.cc c++20 "modernize-use-std-format.StrictMode: true" "" "1" <<'XEOF'
format.cc:11:10: warning: use 'std::format' instead of 'StrFormat'
format.cc:6:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:7:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:8:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:9:12: warning: use 'std::format' instead of 'StrFormat'
--- fixed
#include <format>
#include <string>
#include <cstddef>
namespace absl { std::string StrFormat(const char*, ...); }
namespace my { std::string fmt(const char*, ...); std::string fmt2(int, const char*, ...); }
std::string f(const char* n, std::string s, int i, unsigned u, const unsigned char* p) {
  auto a = std::format("hi {} {}\n", n, 1);
  auto b = std::format("{}|{:5.2f}|{{}}", s, 1.0);
  auto c = std::format("plain");
  auto d = std::format("{} {} {} {}", static_cast<unsigned int>(i), static_cast<int>(u), reinterpret_cast<const char *>(p), static_cast<const void *>(p));
  auto e = my::fmt("%c %-4d %+d", 65, i, i);
  return std::format("{:{}}", i, 3);
}
XEOF
options9_case "format header" modernize-use-std-format format.cc c++20 "modernize-use-std-format.FormatHeader: 'my.h', modernize-use-std-format.IncludeStyle: google" "" "1" <<'XEOF'
format.cc:11:10: warning: use 'std::format' instead of 'StrFormat'
format.cc:6:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:7:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:8:12: warning: use 'std::format' instead of 'StrFormat'
format.cc:9:12: warning: use 'std::format' instead of 'StrFormat'
--- fixed
#include <string>
#include <cstddef>

#include "my.h"
namespace absl { std::string StrFormat(const char*, ...); }
namespace my { std::string fmt(const char*, ...); std::string fmt2(int, const char*, ...); }
std::string f(const char* n, std::string s, int i, unsigned u, const unsigned char* p) {
  auto a = std::format("hi {} {}\n", n, 1);
  auto b = std::format("{}|{:5.2f}|{{}}", s, 1.0);
  auto c = std::format("plain");
  auto d = std::format("{} {} {} {}", i, u, reinterpret_cast<const char *>(p), static_cast<const void *>(p));
  auto e = my::fmt("%c %-4d %+d", 65, i, i);
  return std::format("{:{}}", i, 3);
}
XEOF
options9_case "format custom" modernize-use-std-format format.cc c++20 "modernize-use-std-format.StrFormatLikeFunctions: 'my::fmt', modernize-use-std-format.ReplacementFormatFunction: 'fmt::format'" "" "1" <<'XEOF'
format.cc:10:12: warning: use 'fmt::format' instead of 'fmt'
--- fixed
#include <string>
#include <cstddef>
namespace absl { std::string StrFormat(const char*, ...); }
namespace my { std::string fmt(const char*, ...); std::string fmt2(int, const char*, ...); }
std::string f(const char* n, std::string s, int i, unsigned u, const unsigned char* p) {
  auto a = absl::StrFormat("hi %s %d\n", n, 1);
  auto b = absl::StrFormat("%s|%5.2f|{}", s.c_str(), 1.0);
  auto c = absl::StrFormat("plain");
  auto d = absl::StrFormat("%u %d %s %p", i, u, p, p);
  auto e = fmt::format("{:c} {:<4} {:+}", 65, i, i);
  return absl::StrFormat("%*d", 3, i);
}
XEOF
options9_case "auto_ptr" modernize-replace-auto-ptr autoptr.cc c++14 "" "" "1" <<'XEOF'
autoptr.cc:2:17: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:2:41: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:2:62: warning: use std::move to transfer ownership
autoptr.cc:3:6: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:4:13: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:5:129: warning: use std::move to transfer ownership
autoptr.cc:5:13: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:5:142: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:5:172: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:5:207: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:5:43: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:5:61: warning: use std::move to transfer ownership
autoptr.cc:5:68: warning: use std::move to transfer ownership
autoptr.cc:5:73: warning: use std::move to transfer ownership
autoptr.cc:5:82: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:5:98: warning: use std::move to transfer ownership
autoptr.cc:6:27: warning: auto_ptr is deprecated, use unique_ptr instead
autoptr.cc:6:6: warning: auto_ptr is deprecated, use unique_ptr instead
--- fixed
#include <memory>
#include <utility>
struct S { std::unique_ptr<int> p; S(std::unique_ptr<int> q) : p(std::move(q)) {} };
std::unique_ptr<int> make();
void g(std::unique_ptr<int>);
void f(std::unique_ptr<int> a, S *s) { std::unique_ptr<int> b = std::move(a); b = std::move(a); g(std::move(b)); std::unique_ptr<int> c(std::move(b)); g(make()); c = make(); b = std::move(s->p); g(std::unique_ptr<int>(new int)); std::unique_ptr<int> d(new int); d = std::unique_ptr<int>(); }
std::unique_ptr<int> h(std::unique_ptr<int> x) { return x; }
XEOF
options9_case "random_shuffle" modernize-replace-random-shuffle shuffle.cc c++14 "" "" "1" <<'XEOF'
shuffle.cc:6:3: warning: 'std::random_shuffle' has been removed in C++17; use 'std::shuffle' instead
shuffle.cc:7:3: warning: 'std::random_shuffle' has been removed in C++17; use 'std::shuffle' and an alternative random mechanism instead
--- fixed
#include <algorithm>
#include <random>
#include <vector>
#include <cstdlib>
int rng(int n);
void f(std::vector<int> v, int *a) {
  std::shuffle(v.begin(), v.end(), std::mt19937(std::random_device()()));
  std::shuffle(a, a + 3, std::mt19937(std::random_device()()));
}
XEOF
options9_case "reset release" misc-uniqueptr-reset-release release.cc c++14 "" "" "1" <<'XEOF'
release.cc:4:5: warning: prefer 'unique_ptr<>' assignment over 'release' and 'reset'
release.cc:5:8: warning: prefer 'unique_ptr<>' assignment over 'release' and 'reset'
release.cc:6:7: warning: prefer 'unique_ptr<>' assignment over 'release' and 'reset'
release.cc:7:5: warning: prefer 'unique_ptr<>' assignment over 'release' and 'reset'
release.cc:8:5: warning: prefer 'unique_ptr<>' assignment over 'release' and 'reset'
--- fixed
#include <memory>
#include <utility>
struct S { std::unique_ptr<int> p; std::unique_ptr<int> get(); };
void f(std::unique_ptr<int>& a, std::unique_ptr<int>& b, S *s, S t, std::unique_ptr<int>* pp) {
  a = std::move(b);
  s->p = std::move(t.p);
  *pp = std::move(a);
  a = std::move(*pp);
  a = t.get();
}
XEOF
options9_case "array index no header" cppcoreguidelines-pro-bounds-constant-array-index index.cc c++17 "" "" "1" <<'XEOF'
index.cc:4:13: warning: do not use array subscript when the index is not an integer constant expression
index.cc:4:25: warning: do not use array subscript when the index is not an integer constant expression
index.cc:4:31: warning: do not use array subscript when the index is not an integer constant expression
index.cc:4:3: warning: do not use array subscript when the index is not an integer constant expression
index.cc:5:24: warning: do not use array subscript when the index is not an integer constant expression
--- fixed
#include <array>
void f(int i, int *p) {
  int a[10]; int m[2][3];
  a[i] = 1; a[i + 1] += a[i]; m[i][i] = 2; p[i] = 3;
  std::array<int,3> b; b[i] = 2;
}
XEOF
options9_case "gsl::at index.cc" cppcoreguidelines-pro-bounds-constant-array-index index.cc c++17 "cppcoreguidelines-pro-bounds-constant-array-index.GslHeader: 'gsl/gsl'" "" "1" <<'XEOF'
index.cc:4:13: warning: do not use array subscript when the index is not an integer constant expression
index.cc:4:25: warning: do not use array subscript when the index is not an integer constant expression
index.cc:4:31: warning: do not use array subscript when the index is not an integer constant expression
index.cc:4:3: warning: do not use array subscript when the index is not an integer constant expression
index.cc:5:24: warning: do not use array subscript when the index is not an integer constant expression
--- fixed
#include <array>

#include "gsl/gsl"
void f(int i, int *p) {
  int a[10]; int m[2][3];
  gsl::at(a, i) = 1; gsl::at(a, i + 1) += gsl::at(a, i); gsl::at(m[i], i) = 2; p[i] = 3;
  std::array<int,3> b; gsl::at(b, i) = 2;
}
XEOF
options9_case "gsl::at array.cc" cppcoreguidelines-pro-bounds-constant-array-index array.cc c++17 "cppcoreguidelines-pro-bounds-constant-array-index.GslHeader: '<gsl/gsl>'" "" "1" <<'XEOF'
array.cc:4:10: warning: do not use array subscript when the index is not an integer constant expression
array.cc:4:3: warning: do not use array subscript when the index is not an integer constant expression
--- fixed
#include <array>
#include <gsl/gsl>
void f(int i, std::array<int,3> &b, const std::array<int,3> c) {
  constexpr int k = 1;
  gsl::at(b, i) = gsl::at(c, i + 1) + b[0] + c[k];
}
XEOF
options9_case "std numbers" modernize-use-std-numbers numbers.cc c++20 "modernize-use-std-numbers.IncludeStyle: llvm" "" "1" <<'XEOF'
numbers.cc:4:14: warning: prefer 'std::numbers::pi' to this literal, differs by '3.59e-09'
numbers.cc:5:13: warning: prefer 'std::numbers::pi_v<float>' to this literal, differs by '8.74e-08'
numbers.cc:6:12: warning: prefer 'std::numbers::sqrt2' to this formula
numbers.cc:6:27: warning: prefer 'std::numbers::sqrt3' to this formula
numbers.cc:6:42: warning: prefer 'std::numbers::ln2' to this formula
numbers.cc:6:56: warning: prefer 'std::numbers::e' to this formula
numbers.cc:7:12: warning: prefer 'std::numbers::sqrt3' to this formula
numbers.cc:7:27: warning: prefer 'std::numbers::e_v<long double>' to this literal, differs by '4.59e-10'
numbers.cc:7:8: warning: prefer 'std::numbers::inv_sqrt3' to this formula
numbers.cc:8:18: warning: prefer 'std::numbers::sqrt2' to this formula
--- fixed
#include <cmath>
#include <numbers>
#include <vector>
double f(double x, float y) {
  double a = std::numbers::pi + x;
  float b = std::numbers::pi_v<float> * y;
  a += 1 / std::numbers::sqrt2 + std::numbers::sqrt3 + std::numbers::ln2 + std::numbers::e;
  a += std::numbers::inv_sqrt3 + std::numbers::e_v<long double>;
  return a + b + std::numbers::sqrt2;
}
XEOF
options9_case "member-init assign false" cppcoreguidelines-pro-type-member-init member.cc c++20 "cppcoreguidelines-pro-type-member-init.UseAssignment: false" "" "1" <<'XEOF'
member.cc:11:12: warning: uninitialized record type: 'y'
member.cc:12:8: warning: constructor does not initialize these fields: a, b
member.cc:2:184: warning: constructor does not initialize these fields: x, e, c, b, p, f, d, u, ll, w, c16, l, ull, sc, uc
member.cc:4:1: warning: constructor does not initialize these fields: x, y
member.cc:5:52: warning: constructor does not initialize these fields: x, a, us
member.cc:9:1: warning: constructor does not initialize these fields: n, k, ld, x, fp
--- fixed
enum E { A };
struct T { int x{}; E e; char c{}; bool b{}; int *p{}; float f{}; double d{}; unsigned u{}; long long ll{}; wchar_t w{}; char16_t c16{}; long l{}; unsigned long long ull{}; signed char sc{}; unsigned char uc{}; T() {} };
struct U { int x{}, y{}; int z; U(); };
U::U() : z(1) {}
struct V { int x{}; int a[3]{}; unsigned short us : 3{}; V(int) {} };
#include <stddef.h>
#include <stdint.h>
struct W { size_t n{}; uint32_t k{}; long double ld{}; struct X *x{}; void (*fp)(int){}; W(); };
W::W() {}
struct Y { int a; double b; };
void h() { Y y{}; int z; }
struct Z { int a{}; bool b{}; virtual void v(); };
void i() { Z z; }
XEOF
options9_case "member-init assign true" cppcoreguidelines-pro-type-member-init member.cc c++20 "cppcoreguidelines-pro-type-member-init.UseAssignment: true" "" "1" <<'XEOF'
member.cc:11:12: warning: uninitialized record type: 'y'
member.cc:12:8: warning: constructor does not initialize these fields: a, b
member.cc:2:184: warning: constructor does not initialize these fields: x, e, c, b, p, f, d, u, ll, w, c16, l, ull, sc, uc
member.cc:4:1: warning: constructor does not initialize these fields: x, y
member.cc:5:52: warning: constructor does not initialize these fields: x, a, us
member.cc:9:1: warning: constructor does not initialize these fields: n, k, ld, x, fp
--- fixed
enum E { A };
struct T { int x = 0; E e; char c = 0; bool b = false; int *p = nullptr; float f = 0.0F; double d = 0.0; unsigned u = 0U; long long ll = 0LL; wchar_t w = 0; char16_t c16 = 0; long l = 0L; unsigned long long ull = 0ULL; signed char sc = 0; unsigned char uc = 0U; T() {} };
struct U { int x = 0, y = 0; int z; U(); };
U::U() : z(1) {}
struct V { int x = 0; int a[3]{}; unsigned short us : 3 = 0U; V(int) {} };
#include <stddef.h>
#include <stdint.h>
struct W { size_t n = 0UL; uint32_t k = 0U; long double ld = 0.0L; struct X *x = nullptr; void (*fp)(int) = nullptr; W(); };
W::W() {}
struct Y { int a; double b; };
void h() { Y y{}; int z; }
struct Z { int a = 0; bool b = false; virtual void v(); };
void i() { Z z; }
XEOF
options9_case "bind permissive" modernize-avoid-bind bind.cc c++17 "modernize-avoid-bind.PermissiveParameterList: true" "" "1" <<'XEOF'
bind.cc:4:12: warning: prefer a lambda to std::bind
bind.cc:5:12: warning: prefer a lambda to std::bind
--- fixed
#include <functional>
int g(int a,int b);
void k(){
  auto d = [](auto && PH1, auto && PH2, auto && ...) { return g(std::forward<decltype(PH1)>(PH1), std::forward<decltype(PH2)>(PH2)); };
  auto e = [](auto && PH1, auto && PH2, auto && ...) { return g(std::forward<decltype(PH2)>(PH2), std::forward<decltype(PH1)>(PH1)); };
}
XEOF
options9_case "sign explicit casts" modernize-use-integer-sign-comparison casts.cc c++20 "" "" "1" <<'XEOF'
casts.cc:10:7: warning: comparison between 'signed' and 'unsigned' integers
casts.cc:5:7: warning: comparison between 'signed' and 'unsigned' integers
casts.cc:6:7: warning: comparison between 'signed' and 'unsigned' integers
casts.cc:8:7: warning: comparison between 'signed' and 'unsigned' integers
--- fixed
#include <utility>
#include <vector>
int h();
void g(int a, unsigned b, std::vector<int> v, int c) {
  bool r;
  r = std::cmp_greater(v.size(), b);
  r = std::cmp_greater(v.size(), c);
  r = static_cast<int>(b) == h();
  r = std::cmp_equal(h(), b);
  r = static_cast<unsigned>(h()) == c;
  r = std::cmp_equal(b, c);
  r = static_cast<unsigned long>(a) == v.size();
}
XEOF
cat > "$TMP/options9/src/heads.cc" <<'XEOF'
#include <vector>
struct State { struct Impl; };
struct State::Impl {
  std::vector<int> v;
  int tmname;
};
State::Impl g;
struct Out { int v; Out(); };
Out::Out() {}
XEOF
options9_case "qualified class head keeps its column" cppcoreguidelines-pro-type-member-init heads.cc c++17 "" "" "" <<'XEOF'
heads.cc:3:15: warning: constructor does not initialize these fields: tmname
heads.cc:9:1: warning: constructor does not initialize these fields: v
XEOF
cat > "$TMP/options9/src/null.cc" <<'XEOF'
void g(int n, void (*d)(void *));
void h() {
  g(1, 0);
}
XEOF
options9_case "a zero only the types make a pointer is fixed" modernize-use-nullptr null.cc c++17 "" "" "1" <<'XEOF'
null.cc:3:8: warning: use nullptr
--- fixed
void g(int n, void (*d)(void *));
void h() {
  g(1, nullptr);
}
XEOF
