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
