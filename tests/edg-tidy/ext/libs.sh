# libs: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# The expected lines are clang-tidy 23's for the same fixtures.

mkdir -p "$TMP/libs/x"

# libs_case label checks file args...: the warnings of one file, without its directory.
libs_case() {
  local label="$1" checks="$2" file="$3"; shift 3
  local got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$checks" "$TMP/libs/$file" -- "$@" | sed -n 's#^.*/##; /: warning: /p' | grep "^$file:" |
    LC_ALL=C sort -t: -k2n -k3n -k4)" || true
  assert_eq "libs $label" "$got" "$want"
}

cat > "$TMP/libs/absl.h" <<'EOF'
namespace std {
template <class C> struct basic_string {
  static const unsigned long npos = -1;
  basic_string(); ~basic_string(); basic_string(const char *); basic_string(const basic_string &);
  unsigned long find(const char *, unsigned long = 0) const;
  unsigned long find(C, unsigned long = 0) const;
  unsigned long rfind(const char *, unsigned long = npos) const;
  unsigned long find(const basic_string &, unsigned long = 0) const;
  basic_string &operator=(const basic_string &);
  basic_string &operator+=(const basic_string &);
  const char *c_str() const;
  unsigned long size() const;
};
typedef basic_string<char> string;
struct string_view { string_view(); string_view(const char *); string_view(const string &);
  static const unsigned long npos = -1;
  unsigned long find(string_view, unsigned long = 0) const; unsigned long find(char, unsigned long = 0) const; };
}
namespace absl {
typedef long int64;
class Duration { public: Duration();
  Duration &operator*=(long); Duration &operator/=(long);
  Duration &operator*=(float); Duration &operator*=(double); Duration &operator/=(float); Duration &operator/=(double);
  template <class T> Duration &operator*=(T); template <class T> Duration &operator/=(T); };
template <class T> Duration operator*(Duration, T); template <class T> Duration operator*(T, Duration);
template <class T> Duration operator/(Duration, T);
class Time {};
Duration operator+(Duration, Duration); Duration operator-(Duration, Duration);
bool operator==(Duration, Duration); bool operator<(Duration, Duration); bool operator>(Duration, Duration);
bool operator<=(Duration, Duration); bool operator>=(Duration, Duration); bool operator!=(Duration, Duration);
bool operator==(Time, Time); bool operator<(Time, Time); bool operator>(Time, Time);
bool operator<=(Time, Time); bool operator>=(Time, Time);
Duration operator-(Time, Time); Time operator+(Time, Duration); Time operator-(Time, Duration);
long operator/(Duration, Duration);
double FDivDuration(Duration, Duration);
Duration ZeroDuration();
#define F(N) Duration N(long); Duration N(int); Duration N(float); Duration N(double); \
  double ToDouble##N(Duration); long ToInt64##N(Duration);
F(Hours) F(Minutes) F(Seconds) F(Milliseconds) F(Microseconds) F(Nanoseconds)
long ToUnixSeconds(Time); long ToUnixMillis(Time); long ToUnixNanos(Time); long ToUnixMicros(Time);
long ToUnixHours(Time); long ToUnixMinutes(Time);
Time FromUnixSeconds(long); Time FromUnixMillis(long); Time FromUnixMinutes(long); Time FromUnixHours(long);
Time FromUnixNanos(long); Time FromUnixMicros(long);
Time Now();
template <class F> struct Cleanup { Cleanup(F) {} ~Cleanup() {} };
template <class F> Cleanup<F> MakeCleanup(F f) { return Cleanup<F>(f); }
struct ByChar { ByChar(char); }; struct ByAnyChar { ByAnyChar(const char *); };
struct MaxSplits { MaxSplits(const char *, int); MaxSplits(char, int); };
struct Splitter {};
Splitter StrSplit(std::string_view, const char *);
Splitter StrSplit(std::string_view, char);
Splitter StrSplit(std::string_view, ByAnyChar);
Splitter StrSplit(std::string_view, MaxSplits);
struct AlphaNum { AlphaNum(int); AlphaNum(const char *); template <class A> AlphaNum(const std::basic_string<A> &); AlphaNum(std::string_view); };
std::string StrCat(); std::string StrCat(const AlphaNum &);
std::string StrCat(const AlphaNum &, const AlphaNum &);
std::string StrCat(const AlphaNum &, const AlphaNum &, const AlphaNum &);
void StrAppend(std::string *, const AlphaNum &);
void StrAppend(std::string *, const AlphaNum &, const AlphaNum &);
namespace strings_internal { void f(); struct S {}; }
namespace container_internal { extern int v; }
}
EOF
cat > "$TMP/libs/dur.cc" <<'EOF'
#include "absl.h"
void add(absl::Duration d, absl::Time t, long x) {
  long a = absl::ToUnixSeconds(t) + absl::ToInt64Seconds(d);
  long b = absl::ToInt64Seconds(d) + absl::ToUnixSeconds(t);
  long c = absl::ToInt64Seconds(d) + absl::ToInt64Seconds(d);
  long e = x + absl::ToInt64Seconds(d);
  double f = absl::ToDoubleMinutes(d) + 3;
}
void sub(absl::Duration d, absl::Time t, long x) {
  long a = absl::ToInt64Seconds(d) - x;
  long b = x - absl::ToInt64Seconds(d);
  long c = absl::ToInt64Seconds(d) - absl::ToInt64Seconds(d);
  long e = absl::ToUnixSeconds(t) - x;
  long f = x - absl::ToUnixSeconds(t);
  long g = absl::ToUnixSeconds(t) - absl::ToUnixSeconds(t);
  long h = absl::ToUnixSeconds(t) - absl::ToInt64Seconds(d);
}
void cmp(absl::Duration d, absl::Time t, long x) {
  bool a = x < absl::ToInt64Seconds(d);
  bool b = absl::ToDoubleMilliseconds(d) == 3.0;
  bool c = absl::ToInt64Seconds(d) >= absl::ToInt64Seconds(d);
  bool e = absl::ToUnixSeconds(t) > x;
  bool f = x != absl::ToUnixMillis(t);
  bool g = absl::ToUnixSeconds(t) == absl::ToUnixSeconds(t);
  bool h = x == 3;
  if (absl::ToInt64Nanoseconds(d) != 0) {}
}
void cast(absl::Duration d) {
  double a = static_cast<double>(absl::ToInt64Seconds(d));
  double b = (double)absl::ToInt64Seconds(d);
  double c = double(absl::ToInt64Minutes(d));
  long e = static_cast<long>(absl::ToDoubleSeconds(d));
  long f = (long)absl::ToDoubleHours(d);
  float g = static_cast<float>(absl::ToInt64Seconds(d));
  double h = absl::ToInt64Seconds(d);
  long i = static_cast<long>(absl::ToInt64Seconds(d));
  int j = static_cast<int>(absl::ToDoubleSeconds(d));
}
void div(absl::Duration d, absl::Duration e) {
  double a = d / e;
  float b = d / e;
  long c = d / e;
  double f = (d / e) + 1;
  double g = static_cast<double>(d / e);
  double h = absl::FDivDuration(d, e);
}
void factory(int x, double y) {
  absl::Duration a = absl::Seconds(2.0);
  absl::Duration b = absl::Seconds(static_cast<double>(x));
  absl::Duration c = absl::Minutes((float)x);
  absl::Duration e = absl::Hours(2.5);
  absl::Duration f = absl::Seconds(y);
  absl::Duration g = absl::Seconds(-3.0f);
  absl::Duration h = absl::Seconds(0);
  absl::Duration i = absl::Minutes(0.0);
  absl::Duration j = absl::Seconds(x * 60);
  absl::Duration k = absl::Milliseconds(1000 * x);
  absl::Duration l = absl::Seconds(x / 60);
  absl::Duration m = absl::Seconds(x * 3600);
  absl::Duration n = absl::Microseconds(x * 1000);
  absl::Duration o = absl::Hours(x * 24);
  absl::Duration p = absl::Seconds(x * 0.001);
  absl::Duration q = absl::Seconds(x / 1000.0);
  absl::Duration r = absl::Seconds(x);
}
void unnecessary(absl::Duration d, absl::Time t) {
  absl::Duration a = absl::Seconds(absl::ToDoubleSeconds(d));
  absl::Duration b = absl::Minutes(absl::ToInt64Minutes(d));
  absl::Duration c = absl::Seconds(absl::ToInt64Minutes(d));
  absl::Duration e = absl::Seconds(d / absl::Seconds(1));
  absl::Duration f = absl::Seconds(absl::FDivDuration(d, absl::Seconds(1)));
}
void tsub(absl::Time t, absl::Duration d, long x) {
  absl::Duration a = absl::Seconds(absl::ToUnixSeconds(t) - x);
  absl::Duration b = absl::Seconds(x - absl::ToUnixSeconds(t));
  long c = absl::ToUnixSeconds(t) - x;
  absl::Duration e = absl::Minutes(absl::ToUnixMinutes(t) - absl::ToUnixMinutes(t));
}
struct Conv { operator long() const; };
void up(absl::Duration d, Conv c, int i, long l, float f) {
  d *= c;
  d /= c;
  absl::Duration a = d * c;
}
EOF
echo "=== libs: abseil durations ==="
libs_case "abseil durations" 'abseil-duration-*,abseil-time-*,abseil-upgrade-*' dur.cc -std=c++17 <<'EOF'
dur.cc:3:12: warning: perform addition in the duration domain [abseil-duration-addition]
dur.cc:4:12: warning: perform addition in the duration domain [abseil-duration-addition]
dur.cc:10:12: warning: perform subtraction in the duration domain [abseil-duration-subtraction]
dur.cc:12:12: warning: perform subtraction in the duration domain [abseil-duration-subtraction]
dur.cc:14:12: warning: perform subtraction in the time domain [abseil-time-subtraction]
dur.cc:15:12: warning: perform subtraction in the time domain [abseil-time-subtraction]
dur.cc:19:12: warning: perform comparison in the duration domain [abseil-duration-comparison]
dur.cc:20:12: warning: perform comparison in the duration domain [abseil-duration-comparison]
dur.cc:21:12: warning: perform comparison in the duration domain [abseil-duration-comparison]
dur.cc:22:12: warning: perform comparison in the time domain [abseil-time-comparison]
dur.cc:24:12: warning: perform comparison in the time domain [abseil-time-comparison]
dur.cc:29:14: warning: duration should be converted directly to a floating-point number rather than through a type cast [abseil-duration-conversion-cast]
dur.cc:30:14: warning: duration should be converted directly to a floating-point number rather than through a type cast [abseil-duration-conversion-cast]
dur.cc:31:14: warning: duration should be converted directly to a floating-point number rather than through a type cast [abseil-duration-conversion-cast]
dur.cc:32:12: warning: duration should be converted directly to an integer rather than through a type cast [abseil-duration-conversion-cast]
dur.cc:33:12: warning: duration should be converted directly to an integer rather than through a type cast [abseil-duration-conversion-cast]
dur.cc:34:13: warning: duration should be converted directly to a floating-point number rather than through a type cast [abseil-duration-conversion-cast]
dur.cc:37:11: warning: duration should be converted directly to an integer rather than through a type cast [abseil-duration-conversion-cast]
dur.cc:48:22: warning: use the integer version of absl::Seconds [abseil-duration-factory-float]
dur.cc:49:22: warning: use the integer version of absl::Seconds [abseil-duration-factory-float]
dur.cc:50:22: warning: use the integer version of absl::Minutes [abseil-duration-factory-float]
dur.cc:54:22: warning: use ZeroDuration() for zero-length time intervals [abseil-duration-factory-scale]
dur.cc:55:22: warning: use ZeroDuration() for zero-length time intervals [abseil-duration-factory-scale]
dur.cc:55:22: warning: use the integer version of absl::Minutes [abseil-duration-factory-float]
dur.cc:56:22: warning: internal duration scaling can be removed [abseil-duration-factory-scale]
dur.cc:57:22: warning: internal duration scaling can be removed [abseil-duration-factory-scale]
dur.cc:59:22: warning: internal duration scaling can be removed [abseil-duration-factory-scale]
dur.cc:60:22: warning: internal duration scaling can be removed [abseil-duration-factory-scale]
dur.cc:62:22: warning: internal duration scaling can be removed [abseil-duration-factory-scale]
dur.cc:63:22: warning: internal duration scaling can be removed [abseil-duration-factory-scale]
dur.cc:67:22: warning: remove unnecessary absl::Duration conversions [abseil-duration-unnecessary-conversion]
dur.cc:68:22: warning: remove unnecessary absl::Duration conversions [abseil-duration-unnecessary-conversion]
dur.cc:70:22: warning: remove unnecessary absl::Duration conversions [abseil-duration-unnecessary-conversion]
dur.cc:71:22: warning: remove unnecessary absl::Duration conversions [abseil-duration-unnecessary-conversion]
dur.cc:74:22: warning: perform subtraction in the time domain [abseil-time-subtraction]
dur.cc:75:22: warning: perform subtraction in the time domain [abseil-time-subtraction]
dur.cc:77:22: warning: perform subtraction in the time domain [abseil-time-subtraction]
dur.cc:81:8: warning: implicit conversion to 'int64_t' is deprecated in this context; use an explicit cast instead [abseil-upgrade-duration-conversions]
dur.cc:82:8: warning: implicit conversion to 'int64_t' is deprecated in this context; use an explicit cast instead [abseil-upgrade-duration-conversions]
dur.cc:83:26: warning: implicit conversion to 'int64_t' is deprecated in this context; use an explicit cast instead [abseil-upgrade-duration-conversions]
EOF

cat > "$TMP/libs/ab.cc" <<'EOF'
#include "absl.h"
void cl() {
  auto a = absl::MakeCleanup([] {});
  const auto b = absl::MakeCleanup([] {});
  absl::Cleanup<int (*)()> c = absl::MakeCleanup((int (*)())0);
  absl::Cleanup d = absl::MakeCleanup([] {});
  absl::Cleanup e([] {});
  auto &&f = absl::MakeCleanup([] {});
}
void sp(const std::string &s) {
  absl::StrSplit(s, "a");
  absl::StrSplit(s, "\n");
  absl::StrSplit(s, "ab");
  absl::StrSplit(s, 'a');
  absl::StrSplit(s, "");
  absl::StrSplit(s, "'");
  absl::StrSplit(s, absl::ByAnyChar("x"));
  absl::StrSplit(s, absl::MaxSplits("x", 1));
  absl::ByAnyChar y("z");
}
void in() {
  absl::strings_internal::f();
  absl::strings_internal::S s;
  absl::container_internal::v = 1;
  using absl::strings_internal::f;
}
namespace absl {
int zz;
}
namespace absl { namespace foo { } }
namespace a { namespace absl { } }
void rd(std::string s, std::string t, int n) {
  s = absl::StrCat(absl::StrCat(t, "a"), "b");
  s = absl::StrCat(t, absl::StrCat("a", absl::StrCat(n)), "b");
  absl::StrCat(absl::StrCat(t));
  absl::StrAppend(&s, absl::StrCat("a", "b"));
  absl::StrAppend(&s, "a");
  s = absl::StrCat(s, t);
  s = absl::StrCat(s, t, "x");
  s = absl::StrCat(t, s);
  t = absl::StrCat(s, t);
  s = absl::StrCat(s);
  s = absl::StrCat(s, s);
}
void sw(std::string s, std::string_view v) {
  if (s.find("a") == 0) {}
  if (s.find(s) != 0) {}
  if (0 == s.find('c')) {}
  if (v.find("a") == 0) {}
  if (s.rfind("a", 0) == 0) {}
  if (s.find("a", 1) == 0) {}
  if (s.find("a", 0) == 0) {}
  if (s.find("a") == 1) {}
  if (s.find("a") == std::string::npos) {}
  if (s.find('a') != std::string::npos) {}
  if (std::string::npos == v.find("a")) {}
  if (s.find("a", 1) != std::string::npos) {}
  if (s.find("a", 0) == std::string::npos) {}
  unsigned long p = s.find("a");
  if (s.rfind("a") != std::string::npos) {}
}
EOF
echo "=== libs: abseil misc ==="
libs_case "abseil misc" 'abseil-cleanup-ctad,abseil-faster-strsplit-delimiter,abseil-no-*,abseil-redundant-strcat-calls,abseil-str-cat-append' ab.cc -std=c++17 <<'EOF'
ab.cc:3:3: warning: prefer absl::Cleanup's class template argument deduction pattern in C++17 and higher [abseil-cleanup-ctad]
ab.cc:4:9: warning: prefer absl::Cleanup's class template argument deduction pattern in C++17 and higher [abseil-cleanup-ctad]
ab.cc:11:21: warning: absl::StrSplit() called with a string literal consisting of a single character; consider using the character overload [abseil-faster-strsplit-delimiter]
ab.cc:12:21: warning: absl::StrSplit() called with a string literal consisting of a single character; consider using the character overload [abseil-faster-strsplit-delimiter]
ab.cc:16:21: warning: absl::StrSplit() called with a string literal consisting of a single character; consider using the character overload [abseil-faster-strsplit-delimiter]
ab.cc:22:3: warning: do not reference any 'internal' namespaces; those implementation details are reserved to Abseil [abseil-no-internal-dependencies]
ab.cc:23:3: warning: do not reference any 'internal' namespaces; those implementation details are reserved to Abseil [abseil-no-internal-dependencies]
ab.cc:24:3: warning: do not reference any 'internal' namespaces; those implementation details are reserved to Abseil [abseil-no-internal-dependencies]
ab.cc:25:9: warning: do not reference any 'internal' namespaces; those implementation details are reserved to Abseil [abseil-no-internal-dependencies]
ab.cc:27:11: warning: namespace 'absl' is reserved for implementation of the Abseil library and should not be opened in user code [abseil-no-namespace]
ab.cc:30:11: warning: namespace 'absl' is reserved for implementation of the Abseil library and should not be opened in user code [abseil-no-namespace]
ab.cc:33:7: warning: multiple calls to 'absl::StrCat' can be flattened into a single call [abseil-redundant-strcat-calls]
ab.cc:34:7: warning: multiple calls to 'absl::StrCat' can be flattened into a single call [abseil-redundant-strcat-calls]
ab.cc:35:3: warning: multiple calls to 'absl::StrCat' can be flattened into a single call [abseil-redundant-strcat-calls]
ab.cc:36:3: warning: multiple calls to 'absl::StrCat' can be flattened into a single call [abseil-redundant-strcat-calls]
ab.cc:38:3: warning: call 'absl::StrAppend' instead of 'absl::StrCat' when appending to a string to avoid a performance penalty [abseil-str-cat-append]
ab.cc:39:3: warning: call 'absl::StrAppend' instead of 'absl::StrCat' when appending to a string to avoid a performance penalty [abseil-str-cat-append]
ab.cc:42:3: warning: call to 'absl::StrCat' has no effect [abseil-str-cat-append]
EOF

cat > "$TMP/libs/sc.cc" <<'EOF'
#include <string>
#include <string_view>
namespace absl { using std::string_view; }
void sw(std::string s, std::string_view v, const char *c, std::string t) {
  if (s.find("a") == 0) {}
  if (s.find(t) != 0) {}
  if (0 == s.find('c')) {}
  if (v.find("a") == 0) {}
  if (s.rfind("a", 0) == 0) {}
  if (s.find("a", 1) == 0) {}
  if (s.find("a", 0) == 0) {}
  if (s.find("a") == 1) {}
  if (s.find("a") == std::string::npos) {}
  if (s.find('a') != std::string::npos) {}
  if (std::string::npos == v.find("a")) {}
  if (s.find("a", 1) != std::string::npos) {}
  if (s.find(c, 0) == std::string::npos) {}
  unsigned long p = s.find("a");
  if (s.rfind("a") != std::string::npos) {}
  if (v.find(v) == v.npos) {}
  if (s.compare(0, 1, "a") == 0) {}
  if (s.find(t) == -1) {}
  if (s.find(c) != s.npos) {}
}
EOF
echo "=== libs: abseil find ==="
libs_case "abseil find" 'abseil-string-find-*' sc.cc -std=c++17 <<'EOF'
sc.cc:5:7: warning: use absl::StartsWith instead of find() == 0 [abseil-string-find-startswith]
sc.cc:6:7: warning: use !absl::StartsWith instead of find() != 0 [abseil-string-find-startswith]
sc.cc:7:7: warning: use absl::StartsWith instead of find() == 0 [abseil-string-find-startswith]
sc.cc:8:7: warning: use absl::StartsWith instead of find() == 0 [abseil-string-find-startswith]
sc.cc:9:7: warning: use absl::StartsWith instead of rfind() == 0 [abseil-string-find-startswith]
sc.cc:11:7: warning: use absl::StartsWith instead of find() == 0 [abseil-string-find-startswith]
sc.cc:13:7: warning: use !absl::StrContains instead of find() == npos [abseil-string-find-str-contains]
sc.cc:14:7: warning: use absl::StrContains instead of find() != npos [abseil-string-find-str-contains]
sc.cc:15:7: warning: use !absl::StrContains instead of find() == npos [abseil-string-find-str-contains]
sc.cc:17:7: warning: use !absl::StrContains instead of find() == npos [abseil-string-find-str-contains]
EOF

cat > "$TMP/libs/an2.c" <<'EOF'
#define TEMP_FAILURE_RETRY(x) \
  ({ long r; do r = (long)(x); while (r == -1 && f(0)); r; })
int f(int);
void g(int fd) {
  int a = TEMP_FAILURE_RETRY(f(fd) == -1);
  TEMP_FAILURE_RETRY(f(fd) != -1);
  TEMP_FAILURE_RETRY((f(fd) < 0));
  TEMP_FAILURE_RETRY(f(fd));
  a = TEMP_FAILURE_RETRY(f(fd == 0));
  a = TEMP_FAILURE_RETRY(f(fd)) == -1;
  TEMP_FAILURE_RETRY(a = f(1));
  TEMP_FAILURE_RETRY(f(1) && f(2));
  a = TEMP_FAILURE_RETRY(f(1) > 0);
}
EOF
echo "=== libs: android ==="
libs_case "android" 'android-comparison-in-temp-failure-retry' an2.c -std=gnu11 <<'EOF'
an2.c:5:36: warning: top-level comparison in TEMP_FAILURE_RETRY [android-comparison-in-temp-failure-retry]
an2.c:6:28: warning: top-level comparison in TEMP_FAILURE_RETRY [android-comparison-in-temp-failure-retry]
an2.c:7:29: warning: top-level comparison in TEMP_FAILURE_RETRY [android-comparison-in-temp-failure-retry]
an2.c:13:31: warning: top-level comparison in TEMP_FAILURE_RETRY [android-comparison-in-temp-failure-retry]
EOF

cat > "$TMP/libs/da.c" <<'EOF'
typedef int OSSpinLock;
void OSSpinlockLock(OSSpinLock *);
void OSSpinLockLock(OSSpinLock *);
void OSSpinLockUnlock(OSSpinLock *);
int OSSpinLockTry(OSSpinLock *);
typedef long dispatch_once_t;
void dispatch_once(dispatch_once_t *, void (*)(void));
static OSSpinLock l;
dispatch_once_t gonce;
static dispatch_once_t sonce;
extern dispatch_once_t eonce;
struct S { dispatch_once_t m; };
void f(void) {
  OSSpinLockLock(&l);
  OSSpinLockUnlock(&l);
  OSSpinLockTry(&l);
  OSSpinlockLock(&l);
  void (*p)(OSSpinLock *) = OSSpinLockLock;
  dispatch_once_t once;
  static dispatch_once_t once2;
  dispatch_once_t a, b;
}
void g(dispatch_once_t p, dispatch_once_t *q) {}
EOF
echo "=== libs: darwin c ==="
libs_case "darwin c" 'darwin-*' da.c -std=c11 <<'EOF'
da.c:17:3: warning: use os_unfair_lock_lock() or dispatch queue APIs instead of the deprecated OSSpinLock [darwin-avoid-spinlock]
da.c:19:3: warning: dispatch_once_t variables must have static or global storage duration [darwin-dispatch-once-nonstatic]
da.c:21:3: warning: dispatch_once_t variables must have static or global storage duration [darwin-dispatch-once-nonstatic]
da.c:23:8: warning: dispatch_once_t variables must have static or global storage duration; function parameters should be pointer references [darwin-dispatch-once-nonstatic]
EOF

cat > "$TMP/libs/da.cc" <<'EOF'
typedef int OSSpinLock;
void OSSpinlockLock(OSSpinLock *);
void OSSpinLockLock(OSSpinLock *);
void OSSpinLockUnlock(OSSpinLock *);
int OSSpinLockTry(OSSpinLock *);
typedef long dispatch_once_t;
void dispatch_once(dispatch_once_t *, void (*)(void));
static OSSpinLock l;
dispatch_once_t gonce;
static dispatch_once_t sonce;
extern dispatch_once_t eonce;
struct S { dispatch_once_t m; static int q; };
void f(void) {
  OSSpinLockLock(&l);
  OSSpinLockUnlock(&l);
  OSSpinLockTry(&l);
  OSSpinlockLock(&l);
  void (*p)(OSSpinLock *) = OSSpinLockLock;
  dispatch_once_t once;
  static dispatch_once_t once2;
  dispatch_once_t a, b;
}
void g(dispatch_once_t p, dispatch_once_t *q) {}
struct T { dispatch_once_t m; static dispatch_once_t sm; dispatch_once_t n[2]; };
void h() { auto x = [] { dispatch_once_t z; }; const dispatch_once_t c = 0; }
namespace { dispatch_once_t anon; }
EOF
echo "=== libs: darwin c++ ==="
libs_case "darwin c++" 'darwin-*' da.cc -std=c++17 <<'EOF'
da.cc:17:3: warning: use os_unfair_lock_lock() or dispatch queue APIs instead of the deprecated OSSpinLock [darwin-avoid-spinlock]
da.cc:19:3: warning: dispatch_once_t variables must have static or global storage duration [darwin-dispatch-once-nonstatic]
da.cc:21:3: warning: dispatch_once_t variables must have static or global storage duration [darwin-dispatch-once-nonstatic]
da.cc:23:8: warning: dispatch_once_t variables must have static or global storage duration; function parameters should be pointer references [darwin-dispatch-once-nonstatic]
da.cc:25:26: warning: dispatch_once_t variables must have static or global storage duration [darwin-dispatch-once-nonstatic]
EOF

cat > "$TMP/libs/lk.c" <<'EOF'
void *ERR_PTR(long);
void *ERR_CAST(const void *);
long PTR_ERR(const void *);
int IS_ERR(const void *);
int IS_ERR_OR_NULL(const void *);
int PTR_ERR_OR_ZERO(const void *);
void f(void *p) {
  ERR_PTR(1);
  ERR_CAST(p);
  PTR_ERR(p);
  IS_ERR(p);
  IS_ERR_OR_NULL(p);
  PTR_ERR_OR_ZERO(p);
  (void)IS_ERR(p);
  if (IS_ERR(p)) {}
  int x = IS_ERR(p);
  p, IS_ERR(p);
  for (IS_ERR(p); ; IS_ERR(p)) ;
  if (p) IS_ERR(p); else IS_ERR(p);
  while (p) IS_ERR(p);
  p ? IS_ERR(p) : 0;
  switch (x) { case 1: IS_ERR(p); }
}
int g(void *p) { return IS_ERR(p); }
EOF
echo "=== libs: linuxkernel ==="
libs_case "linuxkernel" 'linuxkernel-*' lk.c -std=gnu11 <<'EOF'
lk.c:8:3: warning: result from function 'ERR_PTR' is unused [linuxkernel-must-check-errs]
lk.c:9:3: warning: result from function 'ERR_CAST' is unused [linuxkernel-must-check-errs]
lk.c:10:3: warning: result from function 'PTR_ERR' is unused [linuxkernel-must-check-errs]
lk.c:11:3: warning: result from function 'IS_ERR' is unused [linuxkernel-must-check-errs]
lk.c:12:3: warning: result from function 'IS_ERR_OR_NULL' is unused [linuxkernel-must-check-errs]
lk.c:13:3: warning: result from function 'PTR_ERR_OR_ZERO' is unused [linuxkernel-must-check-errs]
EOF

cat > "$TMP/libs/bo.cc" <<'EOF'
#include <string>
namespace boost { template <class T, class S> T lexical_cast(const S &); }
struct C { };
void f(int i, double d, long long ll, unsigned u, char c, bool b, const char *s, float ff, short sh, unsigned long ul, long double ld, wchar_t w, signed char sc) {
  auto a = boost::lexical_cast<std::string>(i);
  auto e = boost::lexical_cast<std::string>(d);
  auto g = boost::lexical_cast<std::string>(ll);
  auto h = boost::lexical_cast<std::string>(u);
  auto j = boost::lexical_cast<std::string>(c);
  auto k = boost::lexical_cast<std::string>(b);
  auto l = boost::lexical_cast<std::string>(s);
  auto m = boost::lexical_cast<std::wstring>(i);
  auto n = boost::lexical_cast<std::string>(ff);
  auto o = boost::lexical_cast<std::string>(sh);
  auto p = boost::lexical_cast<std::string>(ul);
  auto q = boost::lexical_cast<std::string>(ld);
  auto r = boost::lexical_cast<std::wstring>(w);
  auto t = boost::lexical_cast<std::string>(sc);
  auto v = boost::lexical_cast<int>("1");
  auto x = boost::lexical_cast<std::u16string>(1);
  using boost::lexical_cast;
  auto y = lexical_cast<std::string>(i + 1);
}
EOF
echo "=== libs: boost ==="
libs_case "boost" 'boost-use-to-string' bo.cc -std=c++17 <<'EOF'
bo.cc:5:12: warning: use std::to_string instead of boost::lexical_cast<std::string> [boost-use-to-string]
bo.cc:7:12: warning: use std::to_string instead of boost::lexical_cast<std::string> [boost-use-to-string]
bo.cc:8:12: warning: use std::to_string instead of boost::lexical_cast<std::string> [boost-use-to-string]
bo.cc:12:12: warning: use std::to_wstring instead of boost::lexical_cast<std::wstring> [boost-use-to-string]
bo.cc:14:12: warning: use std::to_string instead of boost::lexical_cast<std::string> [boost-use-to-string]
bo.cc:15:12: warning: use std::to_string instead of boost::lexical_cast<std::string> [boost-use-to-string]
bo.cc:22:12: warning: use std::to_string instead of boost::lexical_cast<std::string> [boost-use-to-string]
EOF

cat > "$TMP/libs/fu.cc" <<'EOF'
int f(int a, int b = 2);
struct S { S(int x = 1); void m(int = 0); static S make(int = 3); };
struct T { T(const char *p = 0, int = 1); };
void g(S s) {
  f(1);
  f(1, 3);
  s.m();
  s.m(1);
  S a;
  S b(2);
  S c{};
  S *p = new S;
  S::make();
  int x = f(f(1));
  T t;
  S();
  S d = S::make(1);
}
int h(int v = f(0)) { return h(); }
auto t1() -> int;
auto t2() { return 1; }
decltype(auto) t3() { return 1; }
auto l = [](int q) -> int { return q; };
struct U { auto m() -> int; U() {} U(int); operator int() const; };
template <class X> auto t4(X x) -> decltype(x);
template <class X> auto t5(X x) -> X { return x; }
auto (*fp)() -> int;
using F = auto (*)() -> int;
auto main2() -> void {}
struct V { auto operator+(V) -> V; };
auto lam2 = [](auto x) { return [](int) -> int { return 0; }; };
EOF
echo "=== libs: fuchsia ==="
libs_case "fuchsia" 'fuchsia-default-arguments-calls,fuchsia-trailing-return' fu.cc -std=c++17 <<'EOF'
fu.cc:5:3: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:7:5: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:9:5: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:11:5: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:12:14: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:13:3: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:14:11: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:14:13: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:15:5: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:16:3: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:19:15: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:19:30: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu.cc:20:1: warning: a trailing return type is disallowed for this function declaration [fuchsia-trailing-return]
fu.cc:24:12: warning: a trailing return type is disallowed for this function declaration [fuchsia-trailing-return]
fu.cc:26:20: warning: a trailing return type is disallowed for this function declaration [fuchsia-trailing-return]
fu.cc:29:1: warning: a trailing return type is disallowed for this function declaration [fuchsia-trailing-return]
fu.cc:30:12: warning: a trailing return type is disallowed for this function declaration [fuchsia-trailing-return]
EOF

cat > "$TMP/libs/hdr.h" <<'EOF'
namespace {
int a;
}
namespace n { namespace { int b; } }
namespace named { int c; }
namespace
{}
EOF
echo "=== libs: fuchsia header ==="
libs_case "fuchsia header" 'fuchsia-header-anon-namespaces' hdr.h -xc++ -std=c++17 <<'EOF'
hdr.h:1:1: warning: do not use unnamed namespaces in header files [fuchsia-header-anon-namespaces]
hdr.h:4:15: warning: do not use unnamed namespaces in header files [fuchsia-header-anon-namespaces]
hdr.h:6:1: warning: do not use unnamed namespaces in header files [fuchsia-header-anon-namespaces]
EOF

cat > "$TMP/libs/ll.cc" <<'EOF'
#define LIBC_NAMESPACE __llvm_libc
void global_fn() {}
struct GS {};
int gv;
namespace other { void h() {} }
namespace __llvm_libc { void a() {} struct S {}; namespace inner { void b(); } void b() { global_fn(); other::h(); } }
extern "C" void cfn() {}
extern "C" { void cfn2(); }
extern int ev;
typedef int TD;
using UD = int;
enum E { e1 };
template <class T> void tf(T) {}
using other::h;
namespace al = other;
class Fwd;
union U {};
void decl_only(int);
#define M int
EOF
echo "=== libs: llvmlibc namespace ==="
libs_case "llvmlibc namespace" 'llvmlibc-implementation-in-namespace,llvmlibc-callee-namespace' ll.cc -std=c++17 <<'EOF'
ll.cc:2:6: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:3:8: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:4:5: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:5:11: warning: the outermost namespace should be the 'LIBC_NAMESPACE_DECL' macro [llvmlibc-implementation-in-namespace]
ll.cc:6:11: warning: the outermost namespace should be the 'LIBC_NAMESPACE_DECL' macro [llvmlibc-implementation-in-namespace]
ll.cc:6:91: warning: 'global_fn' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
ll.cc:6:104: warning: 'h' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
ll.cc:9:12: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:10:13: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:11:7: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:12:6: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:13:25: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:14:14: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:15:11: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:16:7: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:17:7: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll.cc:18:6: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
EOF

cat > "$TMP/libs/ll2.cc" <<'EOF'
#define LIBC_NAMESPACE_DECL [[gnu::visibility("hidden")]] LIBC_NAMESPACE
#define LIBC_NAMESPACE __llvm_libc_20
namespace LIBC_NAMESPACE { int notok; }
namespace LIBC_NAMESPACE_DECL { int ok; }
namespace __llvm_libc { int old; namespace __builtin { int q; } }
void gfn() {}
namespace foo { int z; }
extern "C" { int cv; }
namespace { int an; }
namespace LIBC_NAMESPACE_DECL {
namespace internal { void g(); }
void f() { gfn(); __builtin_trap(); internal::g(); }
struct S { void m(); S(); static void s(); }; void u(S s) { s.m(); S::s(); auto l = [] {}; l(); }
}
namespace LIBC_NAMESPACE { int reopened; }
EOF
echo "=== libs: llvmlibc macro namespace ==="
libs_case "llvmlibc macro namespace" 'llvmlibc-implementation-in-namespace,llvmlibc-callee-namespace' ll2.cc -std=c++17 <<'EOF'
ll2.cc:3:11: warning: the 'LIBC_NAMESPACE_DECL' macro should start with '[[gnu::visibility("hidden")]] __llvm_libc' [llvmlibc-implementation-in-namespace]
ll2.cc:5:11: warning: the outermost namespace should be the 'LIBC_NAMESPACE_DECL' macro [llvmlibc-implementation-in-namespace]
ll2.cc:6:6: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll2.cc:7:11: warning: the outermost namespace should be the 'LIBC_NAMESPACE_DECL' macro [llvmlibc-implementation-in-namespace]
ll2.cc:9:11: warning: declaration must be enclosed within the 'LIBC_NAMESPACE_DECL' namespace [llvmlibc-implementation-in-namespace]
ll2.cc:12:12: warning: 'gfn' must resolve to a function declared within the namespace defined by the 'LIBC_NAMESPACE' macro [llvmlibc-callee-namespace]
ll2.cc:15:11: warning: the 'LIBC_NAMESPACE_DECL' macro should start with '[[gnu::visibility("hidden")]] __llvm_libc' [llvmlibc-implementation-in-namespace]
EOF

cat > "$TMP/libs/inl.h" <<'EOF'
#define LIBC_INLINE inline
inline void a() {}
LIBC_INLINE void b() {}
constexpr int c() { return 1; }
void d() {}
static inline void e() {}
struct S { void m() {} int n() const; static constexpr int k() { return 1; } S() = default; ~S() {} void o() = delete; };
LIBC_INLINE constexpr int f() { return 1; }
template <class T> inline void g(T) {}
template <class T> constexpr T h(T t) { return t; }
inline int i();
[[nodiscard]] LIBC_INLINE int j() { return 1; }
[[nodiscard]] inline int jj() { return 1; }
EOF
echo "=== libs: llvmlibc inline ==="
libs_case "llvmlibc inline" 'llvmlibc-inline-function-decl' inl.h -xc++ -std=c++17 <<'EOF'
inl.h:2:1: warning: 'a' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:4:1: warning: 'c' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:6:1: warning: 'e' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:7:12: warning: 'm' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:7:39: warning: 'k' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:7:78: warning: 'S' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:7:93: warning: '~S' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:9:20: warning: 'g' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:10:20: warning: 'h' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:11:1: warning: 'i' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
inl.h:13:15: warning: 'jj' must be tagged with the LIBC_INLINE macro; the macro should be placed at the beginning of the declaration [llvmlibc-inline-function-decl]
EOF

cat > "$TMP/libs/inc.c" <<'EOF'
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <float.h>
#include <limits.h>
#include <stdarg.h>
#include <inttypes.h>
  #  include <string.h>
#include <linux/futex.h>
#include <asm/unistd.h>
#include "stdlib.h"
#include <sys/types.h>
EOF
echo "=== libs: llvmlibc includes ==="
libs_case "llvmlibc includes" 'llvmlibc-restrict-system-libc-headers' inc.c -std=c11 <<'EOF'
inc.c:1:1: warning: system include stdio.h not allowed [llvmlibc-restrict-system-libc-headers]
inc.c:9:3: warning: system include string.h not allowed [llvmlibc-restrict-system-libc-headers]
inc.c:12:1: warning: system include stdlib.h not allowed [llvmlibc-restrict-system-libc-headers]
EOF

cat > "$TMP/libs/inc2.cc" <<'EOF'
#include <vector>
#include <cstdio>
#include <cstddef>
#include <utility>
EOF
echo "=== libs: llvmlibc c++ includes ==="
libs_case "llvmlibc c++ includes" 'llvmlibc-restrict-system-libc-headers' inc2.cc -std=c++17 <<'EOF'
inc2.cc:1:1: warning: system include vector not allowed [llvmlibc-restrict-system-libc-headers]
inc2.cc:2:1: warning: system include cstdio not allowed [llvmlibc-restrict-system-libc-headers]
inc2.cc:3:1: warning: system include cstddef not allowed [llvmlibc-restrict-system-libc-headers]
inc2.cc:4:1: warning: system include utility not allowed [llvmlibc-restrict-system-libc-headers]
EOF

cat > "$TMP/libs/fu2.cc" <<'EOF'
#include <string>
void f() {
  std::string a = "x";
  std::string b("x");
}
EOF
echo "=== libs: fuchsia library ctor ==="
libs_case "fuchsia library ctor" 'fuchsia-default-arguments-calls' fu2.cc -std=c++17 <<'EOF'
fu2.cc:3:19: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
fu2.cc:4:15: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
EOF

cat > "$TMP/libs/al.c" <<'EOF'
typedef unsigned int u32;
struct a { char x; int y; };
struct b { int x; int y; };
struct c { char x; char y; char z; };
struct d { char x; int y; char z; } __attribute__((packed));
struct e { char x; int y; } __attribute__((aligned(8)));
struct f { char x; int y; char z; } __attribute__((packed, aligned(8)));
struct g { int a; char b; } __attribute__((aligned(16)));
struct h { char x[3]; };
struct i { double d; char c; };
union u { char c; int i; };
struct k { int x : 3; char y; };
typedef struct { char x; short y; char z; } T;
struct m {};
struct pad { double a; double b; double c; double d; int e; };
EOF
echo "=== libs: altera align ==="
libs_case "altera align" 'altera-struct-pack-align' al.c -std=c11 <<'EOF'
al.c:2:8: warning: accessing fields in struct 'a' is inefficient due to poor alignment; currently aligned to 4 bytes, but recommended alignment is 8 bytes [altera-struct-pack-align]
al.c:3:8: warning: accessing fields in struct 'b' is inefficient due to poor alignment; currently aligned to 4 bytes, but recommended alignment is 8 bytes [altera-struct-pack-align]
al.c:4:8: warning: accessing fields in struct 'c' is inefficient due to poor alignment; currently aligned to 1 bytes, but recommended alignment is 4 bytes [altera-struct-pack-align]
al.c:5:8: warning: accessing fields in struct 'd' is inefficient due to poor alignment; currently aligned to 1 bytes, but recommended alignment is 8 bytes [altera-struct-pack-align]
al.c:8:8: warning: accessing fields in struct 'g' is inefficient due to padding; only needs 5 bytes but is using 16 bytes [altera-struct-pack-align]
al.c:8:8: warning: accessing fields in struct 'g' is inefficient due to poor alignment; currently aligned to 16 bytes, but recommended alignment is 8 bytes [altera-struct-pack-align]
al.c:9:8: warning: accessing fields in struct 'h' is inefficient due to poor alignment; currently aligned to 1 bytes, but recommended alignment is 4 bytes [altera-struct-pack-align]
al.c:10:8: warning: accessing fields in struct 'i' is inefficient due to poor alignment; currently aligned to 8 bytes, but recommended alignment is 16 bytes [altera-struct-pack-align]
al.c:12:8: warning: accessing fields in struct 'k' is inefficient due to poor alignment; currently aligned to 4 bytes, but recommended alignment is 8 bytes [altera-struct-pack-align]
al.c:13:9: warning: accessing fields in struct 'T' is inefficient due to padding; only needs 4 bytes but is using 6 bytes [altera-struct-pack-align]
al.c:13:9: warning: accessing fields in struct 'T' is inefficient due to poor alignment; currently aligned to 2 bytes, but recommended alignment is 4 bytes [altera-struct-pack-align]
al.c:15:8: warning: accessing fields in struct 'pad' is inefficient due to padding; only needs 36 bytes but is using 40 bytes [altera-struct-pack-align]
al.c:15:8: warning: accessing fields in struct 'pad' is inefficient due to poor alignment; currently aligned to 8 bytes, but recommended alignment is 64 bytes [altera-struct-pack-align]
EOF

cat > "$TMP/libs/ur.c" <<'EOF'
void f(int n, int *a) {
  for (int i = 0; i < n; ++i) a[i] = i;
  int i = 0;
  while (i < n) { i++; }
  do { i--; } while (i > 0);
#pragma unroll
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma unroll 4
  for (int i = 0; i < n; ++i) a[i] = i;
  for (int i = 0; i < 4; ++i) a[i] = i;
  for (int i = 0; i < 200; ++i) a[i] = i;
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j) a[j] = i;
#pragma unroll
  for (int i = 0; i < 2000; ++i) a[i] = i;
#pragma nounroll
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma unroll 1
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma clang loop unroll(full)
  for (int i = 0; i < n; ++i) a[i] = i;
}
EOF
echo "=== libs: altera unroll ==="
libs_case "altera unroll" 'altera-unroll-loops' ur.c -std=c11 <<'EOF'
ur.c:2:3: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:4:3: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:5:3: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:7:3: warning: full unrolling requested, but loop bounds are not known; to partially unroll this loop, use the '#pragma unroll <num>' directive [altera-unroll-loops]
ur.c:10:3: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:11:3: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:13:5: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:15:3: warning: loop likely has a large number of iterations and thus cannot be fully unrolled; to partially unroll this loop, use the '#pragma unroll <num>' directive [altera-unroll-loops]
ur.c:17:3: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:19:3: warning: kernel performance could be improved by unrolling this loop with a '#pragma unroll' directive [altera-unroll-loops]
ur.c:21:3: warning: full unrolling requested, but loop bounds are not known; to partially unroll this loop, use the '#pragma unroll <num>' directive [altera-unroll-loops]
EOF

cat > "$TMP/libs/kernel.h" <<'EOF'
EOF
cat > "$TMP/libs/x/Verilog.h" <<'EOF'
EOF
cat > "$TMP/libs/vhdl.h" <<'EOF'
EOF
cat > "$TMP/libs/my_kernel.h" <<'EOF'
EOF
cat > "$TMP/libs/Kernel.cl" <<'EOF'
EOF
cat > "$TMP/libs/VHDL.hpp" <<'EOF'
EOF
cat > "$TMP/libs/kn.c" <<'EOF'
#include "kernel.h"
#include "x/Verilog.h"
#include "vhdl.h"
#include "my_kernel.h"
  #include <Kernel.cl>
#include "VHDL.hpp"
EOF
echo "=== libs: altera kernel name ==="
libs_case "altera kernel name" 'altera-kernel-name-restriction' kn.c -std=c11 -I"$TMP/libs" <<'EOF'
kn.c:5:3: warning: including 'Kernel.cl' may cause additional compilation errors due to the name of the kernel source file; consider renaming the included kernel source file [altera-kernel-name-restriction]
EOF

cat > "$TMP/libs/id.c" <<'EOF'
int get_local_id(int); int get_global_id(int); int get_compute_id(int);
struct S { int f; int g; };
void f(int *a, int n) {
  int tid = get_local_id(0) + 0;
  for (int i = 0; i < tid; i++) {}
  int x = tid + 1;
  while (x) {}
  for (int i = 0; i < n; i++) {}
  int y; y = get_compute_id(0);
  do {} while (y);
  while (get_local_id(0)) {}
  for (int i = 0; i < get_local_id(0) + 1; i++) {}
  int z = x;
  do {} while (z < n);
  struct S s; s.f = get_local_id(1); while (s.f) {}
  int w = get_local_id(0); while (w) {}
  int v; v += tid; while (v) {}
}
EOF
echo "=== libs: altera id ==="
libs_case "altera id" 'altera-id-dependent-backward-branch' id.c -std=c11 <<'EOF'
id.c:5:19: warning: backward branch (for loop) is ID-dependent due to variable reference to 'tid' and may cause performance degradation [altera-id-dependent-backward-branch]
id.c:7:10: warning: backward branch (while loop) is ID-dependent due to variable reference to 'x' and may cause performance degradation [altera-id-dependent-backward-branch]
id.c:12:19: warning: backward branch (for loop) is ID-dependent due to ID function call and may cause performance degradation [altera-id-dependent-backward-branch]
id.c:14:16: warning: backward branch (do loop) is ID-dependent due to variable reference to 'z' and may cause performance degradation [altera-id-dependent-backward-branch]
id.c:17:27: warning: backward branch (while loop) is ID-dependent due to variable reference to 'v' and may cause performance degradation [altera-id-dependent-backward-branch]
EOF

cat > "$TMP/libs/mpi.h" <<'EOF'
typedef int MPI_Datatype; typedef int MPI_Comm; typedef int MPI_Request; typedef int MPI_Op;
typedef struct { int x; } MPI_Status;
#define MPI_COMM_WORLD ((MPI_Comm)0x44000000)
#define MPI_CHAR ((MPI_Datatype)1)
#define MPI_SIGNED_CHAR ((MPI_Datatype)2)
#define MPI_UNSIGNED_CHAR ((MPI_Datatype)3)
#define MPI_WCHAR ((MPI_Datatype)4)
#define MPI_SHORT ((MPI_Datatype)5)
#define MPI_UNSIGNED_SHORT ((MPI_Datatype)6)
#define MPI_INT ((MPI_Datatype)7)
#define MPI_UNSIGNED ((MPI_Datatype)8)
#define MPI_LONG ((MPI_Datatype)9)
#define MPI_UNSIGNED_LONG ((MPI_Datatype)10)
#define MPI_LONG_LONG_INT ((MPI_Datatype)11)
#define MPI_LONG_LONG ((MPI_Datatype)11)
#define MPI_UNSIGNED_LONG_LONG ((MPI_Datatype)12)
#define MPI_FLOAT ((MPI_Datatype)13)
#define MPI_DOUBLE ((MPI_Datatype)14)
#define MPI_LONG_DOUBLE ((MPI_Datatype)15)
#define MPI_BYTE ((MPI_Datatype)16)
#define MPI_INT8_T ((MPI_Datatype)17)
#define MPI_INT32_T ((MPI_Datatype)18)
#define MPI_UINT64_T ((MPI_Datatype)19)
#define MPI_C_BOOL ((MPI_Datatype)20)
#define MPI_CXX_BOOL ((MPI_Datatype)21)
#define MPI_C_FLOAT_COMPLEX ((MPI_Datatype)22)
#define MPI_C_DOUBLE_COMPLEX ((MPI_Datatype)23)
int MPI_Send(const void *, int, MPI_Datatype, int, int, MPI_Comm);
int MPI_Recv(void *, int, MPI_Datatype, int, int, MPI_Comm, MPI_Status *);
int MPI_Isend(const void *, int, MPI_Datatype, int, int, MPI_Comm, MPI_Request *);
int MPI_Bcast(void *, int, MPI_Datatype, int, MPI_Comm);
int MPI_Reduce(const void *, void *, int, MPI_Datatype, MPI_Op, int, MPI_Comm);
int MPI_Allgather(const void *, int, MPI_Datatype, void *, int, MPI_Datatype, MPI_Comm);
EOF
cat > "$TMP/libs/mpi.cc" <<'EOF'
#include "mpi.h"
#include <stdint.h>
typedef int MyInt;
void f(int *ib, char *cb, double *db, float *fb, long *lb, unsigned *ub, int **pp, void *vb) {
  MPI_Send(ib, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(ib, 1, MPI_FLOAT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(cb, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Recv(db, 1, MPI_FLOAT, 0, 0, MPI_COMM_WORLD, 0);
  MPI_Send(vb, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(pp, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&pp[0], 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&ib, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Reduce(ib, fb, 1, MPI_DOUBLE, 0, 0, MPI_COMM_WORLD);
  MPI_Allgather(ib, 1, MPI_LONG, lb, 1, MPI_INT, MPI_COMM_WORLD);
  MyInt m[3]; MyInt *mp = m;
  MPI_Send(m, 1, MPI_FLOAT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(mp, 1, MPI_FLOAT, 0, 0, MPI_COMM_WORLD);
  int32_t i32; int8_t i8; uint64_t u64;
  MPI_Send(&i32, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&i32, 1, MPI_INT32_T, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&i32, 1, MPI_FLOAT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&i8, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&u64, 1, MPI_UNSIGNED_LONG, 0, 0, MPI_COMM_WORLD);
  MPI_Send(ib, 1, MPI_BYTE, 0, 0, MPI_COMM_WORLD);
  MPI_Send(cb, 1, MPI_BYTE, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&pp, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Bcast(&vb, 1, MPI_INT, 0, MPI_COMM_WORLD);
  MPI_Send(ib + 1, 1, MPI_CHAR, 0, 0, MPI_COMM_WORLD);
  MPI_Send(&ib[0], 1, MPI_CHAR, 0, 0, MPI_COMM_WORLD);
  MPI_Send((const void *)ib, 1, MPI_CHAR, 0, 0, MPI_COMM_WORLD);
  MPI_Send(ub, 1, MPI_INT, 0, 0, MPI_COMM_WORLD);
  MPI_Send((char *)ib, 1, MPI_CHAR, 0, 0, MPI_COMM_WORLD);
}
EOF
echo "=== libs: mpi ==="
libs_case "mpi" 'mpi-*' mpi.cc -std=c++17 <<'EOF'
mpi.cc:6:12: warning: buffer type 'int' does not match the MPI datatype 'MPI_FLOAT' [mpi-type-mismatch]
mpi.cc:7:12: warning: buffer type 'char' does not match the MPI datatype 'MPI_INT' [mpi-type-mismatch]
mpi.cc:8:12: warning: buffer type 'double' does not match the MPI datatype 'MPI_FLOAT' [mpi-type-mismatch]
mpi.cc:10:12: warning: buffer is insufficiently dereferenced: pointer->pointer [mpi-buffer-deref]
mpi.cc:11:12: warning: buffer is insufficiently dereferenced: pointer->pointer [mpi-buffer-deref]
mpi.cc:12:12: warning: buffer is insufficiently dereferenced: pointer->pointer [mpi-buffer-deref]
mpi.cc:13:14: warning: buffer type 'int' does not match the MPI datatype 'MPI_DOUBLE' [mpi-type-mismatch]
mpi.cc:13:18: warning: buffer type 'float' does not match the MPI datatype 'MPI_DOUBLE' [mpi-type-mismatch]
mpi.cc:14:17: warning: buffer type 'int' does not match the MPI datatype 'MPI_LONG' [mpi-type-mismatch]
mpi.cc:14:34: warning: buffer type 'long' does not match the MPI datatype 'MPI_INT' [mpi-type-mismatch]
mpi.cc:19:12: warning: buffer type 'int32_t' does not match the MPI datatype 'MPI_INT' [mpi-type-mismatch]
mpi.cc:21:12: warning: buffer type 'int32_t' does not match the MPI datatype 'MPI_FLOAT' [mpi-type-mismatch]
mpi.cc:22:12: warning: buffer type 'int8_t' does not match the MPI datatype 'MPI_INT' [mpi-type-mismatch]
mpi.cc:23:12: warning: buffer type 'uint64_t' does not match the MPI datatype 'MPI_UNSIGNED_LONG' [mpi-type-mismatch]
mpi.cc:26:12: warning: buffer is insufficiently dereferenced: pointer->pointer->pointer [mpi-buffer-deref]
mpi.cc:27:13: warning: buffer is insufficiently dereferenced: pointer->pointer [mpi-buffer-deref]
mpi.cc:28:12: warning: buffer type 'int' does not match the MPI datatype 'MPI_CHAR' [mpi-type-mismatch]
mpi.cc:29:12: warning: buffer type 'int' does not match the MPI datatype 'MPI_CHAR' [mpi-type-mismatch]
mpi.cc:31:12: warning: buffer type 'unsigned int' does not match the MPI datatype 'MPI_INT' [mpi-type-mismatch]
EOF

cat > "$TMP/libs/om.c" <<'EOF'
void f(int n, int *a) {
#pragma omp parallel
  { a[0] = 1; }
#pragma omp parallel default(none) shared(a)
  { a[0] = 1; }
#pragma omp parallel default(shared)
  { a[0] = 1; }
  #  pragma   omp parallel for
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma omp task
  { a[0] = 1; }
#pragma omp teams
  { a[0] = 1; }
#pragma omp for
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma omp target teams distribute parallel for
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma omp taskloop
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma omp simd
  for (int i = 0; i < n; ++i) a[i] = i;
#pragma omp parallel num_threads(4) \
   default(private)
  { a[0] = 1; }
}
EOF
echo "=== libs: openmp ==="
libs_case "openmp" 'openmp-use-default-none' om.c -std=c11 -fopenmp <<'EOF'
om.c:2:1: warning: OpenMP directive 'parallel' does not specify 'default' clause, consider specifying 'default(none)' clause [openmp-use-default-none]
om.c:6:1: warning: OpenMP directive 'parallel' specifies 'default(shared)' clause, consider using 'default(none)' clause instead [openmp-use-default-none]
om.c:8:3: warning: OpenMP directive 'parallel for' does not specify 'default' clause, consider specifying 'default(none)' clause [openmp-use-default-none]
om.c:10:1: warning: OpenMP directive 'task' does not specify 'default' clause, consider specifying 'default(none)' clause [openmp-use-default-none]
om.c:12:1: warning: OpenMP directive 'teams' does not specify 'default' clause, consider specifying 'default(none)' clause [openmp-use-default-none]
om.c:16:1: warning: OpenMP directive 'target teams distribute parallel for' does not specify 'default' clause, consider specifying 'default(none)' clause [openmp-use-default-none]
om.c:18:1: warning: OpenMP directive 'taskloop' does not specify 'default' clause, consider specifying 'default(none)' clause [openmp-use-default-none]
om.c:22:1: warning: OpenMP directive 'parallel' specifies 'default(private)' clause, consider using 'default(none)' clause instead [openmp-use-default-none]
EOF

# Default arguments of braced, thrown and member constructions.
cat > "$TMP/libs/dflt.cpp" <<'EOF'
#include <string>
#include <vector>
struct Error { Error(std::string s, int c = 0) {} };
struct D { D(int a, int b = 1) {} D(std::initializer_list<int>, int = 0) {} };
struct Agg { std::string a; std::vector<int> b; int c; };
struct Arg { std::string name; int n; };
struct B { std::string cond; bool neg; };
struct Fr { bool a; B b; };
void call(int, std::vector<int> v);
void call2(const std::vector<std::string> &v);
void take(std::vector<Arg> a);
void err(Error e);
void line(const std::string &a, const std::string &b);
void f(int x) {
  call(1, {x});
  call(1, {x, x});
  call2({"a", "b"});
  if (x) throw Error{"x"};
  if (x > 1) throw Error("y");
  std::vector<std::vector<std::string>> t = {{"||"}, {"&&"}, {"==", "!="}};
  Agg g{"", {}, 1};
  std::vector<Error> es{Error{"q"}, {"r"}};
  err({"x"});
  err(Error{"x"});
  Error e{"z"};
  Error h = {"z"};
  D d{1};
  D d2{{1, 2}};
  take({{"As", 1}, {"Bs", 2}});
  take({Arg{"As", 1}});
  take({{std::to_string(x), x}});
  take({{"As" + std::to_string(x), 1}});
  Fr last{false, B{"", false}};
  Fr l2{false, {"", false}};
  int out = 0;
  out = 1, line("texkill", "void");
  std::string s = std::string(1, (char)x);
}
struct S { std::vector<int> a; D d; std::string s; Error e;
  S(int n) : a{n, n}, d(n), s("x"), e{"m"} {}
  S() : a({1}), d{2}, e("n") {}
};
std::vector<int> r(int x) { return {x}; }
D r2(int x) { return {x}; }
Error r3() { return {"e"}; }
EOF
echo "=== libs: default arguments of braced constructions ==="
libs_case "braced defaults" 'fuchsia-default-arguments-calls' dflt.cpp -std=c++17 <<'EOF'
dflt.cpp:15:11: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:16:11: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:17:9: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:17:10: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:17:15: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:18:16: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:18:22: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:19:20: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:19:26: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:45: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:46: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:47: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:54: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:55: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:62: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:63: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:20:69: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:21:9: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:22:22: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:22:25: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:22:31: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:22:37: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:22:38: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:23:7: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:23:8: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:24:7: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:24:13: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:25:9: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:25:11: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:26:13: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:26:14: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:27:5: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:28:5: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:29:8: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:29:10: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:29:21: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:30:8: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:30:13: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:31:8: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:32:8: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:33:20: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:34:17: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:36:17: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:36:28: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:37:19: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:40:14: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:40:23: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:40:29: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:40:37: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:40:39: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:41:9: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:41:17: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:41:23: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:41:25: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:43:36: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:44:22: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:45:21: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
dflt.cpp:45:22: warning: calling a function that uses a default argument is disallowed [fuchsia-default-arguments-calls]
EOF

# A file-scope using directive is a declaration outside the namespace too.
mkdir -p "$TMP/usingdir"
printf 'using namespace std;\nnamespace n {}\nint v;\n' > "$TMP/usingdir/y.cpp"
echo "=== using directive outside the libc namespace ==="
out="$("$BIN" --checks='-*,llvmlibc-implementation-in-namespace' "$TMP/usingdir/y.cpp" -- -std=c++17 |
  sed -n 's#^.*/y.cpp:\([0-9]*:[0-9]*\): warning: .*#\1#p' | LC_ALL=C sort -t: -k1n -k2n | tr '\n' ' ')"
assert_eq "libc using directive" "$out" '1:17 2:11 3:5 '

# what is outside every linkage block is outside the namespace.
{
  cat >"$TMP/nsblock.cpp" <<'X'
#ifdef __cplusplus
extern "C" {
#endif
void from_header(int);
extern int hv;
struct HS { int a; };
#ifdef __cplusplus
}
#endif
void from_header(int) {}
int hv = 1;
extern "C" void braceless(void) {}
extern "C" {
void braced(void) {}
int bv;
struct In { int x; };
}
void braced2(void);
extern "C" void d2(void);
void d2(void) {}
struct Fwd;
static void s() {}
template <class E, class C> struct T {};
template <int N> void t() {}
void lam(int n) { auto l = [](const auto &kv) { return kv; }; l(n); }
struct jit { jit *next, *prev; };
extern "C" { struct jit2 { jit2 *next; struct Inner *in; }; }
extern const char al __asm__("zz");
extern "C" const char al2 __asm__("zz2");
X
  out=$("$BIN" --semantic --checks='-*,llvmlibc-implementation-in-namespace' "$TMP/nsblock.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "what is outside every linkage block is outside the namespace" "$out" "10:6 11:5 18:6 20:6 21:8 22:13 23:36 24:23 25:6 26:8 28:19 "
}

# llvmlibc-callee-namespace: static members named for their address, calls a
# template or a generic lambda resolves only in its instantiations, members of
# std defined in the file, default member initializers.  Expected lines are
# clang-tidy 23's.
echo "=== libs: callee namespace in templates ==="
mkdir -p "$TMP/callee"
cat > "$TMP/callee/a.cpp" <<'END'
#include <memory>
#include <vector>
#include <map>
struct St { St* (*f)(int); explicit St(St* (*g)(int)) : f(g) {} };
struct M : St { M() : St(&run) {} static St* run(int) { return nullptr; } };
template <class E> struct T : St {
  E e;
  T() : St(&run) {}
  static St* run(int) { return nullptr; }
  static int bits(double x) { return (int)x; }
  template <int O> static int apply(int x) { return x + O; }
  int eval(double x) { return apply<1>(bits(x + 1)); }
  std::unique_ptr<E> a[4];
  int get(int i) { return a[i]->v; }
};
struct V { int v; int get(int) { return v; } };
template <int N> struct U { V a[N]; int f() { int s = 0; for (int i = 0; i < N; ++i) s += a[i].get(i); return s; } };
int g(std::vector<int>& v, int i) { v[i] = 1; int x = v[i] + v.at(0); auto self = [](auto& s) -> int { return 0; }; return self(self) + x; }
int h(const std::map<int, int>& m) { auto it = m.find(1); return it == m.end() ? 0 : it->second; }
struct R { static void on(int) {} };
void (*gp)(int) = &R::on;
void k() { void (*p)(int) = &R::on; p = R::on; R::on(1); }
struct W { std::vector<int> items_; int f(int i) { return items_[i]; } int* p(int i) { return &items_[i]; } };
int* op = static_cast<int*>(operator new(4));
int use() { U<2> u; T<V> t; return u.f() + t.eval(1) + t.get(0); }
END
out=$("$BIN" --semantic --checks='-*,llvmlibc-callee-namespace' "$TMP/callee/a.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "libs: callee lines of a.cpp" "$got" "5:27 8:13 12:31 12:40 14:31 18:38 18:56 18:128 19:69 19:88 21:20 22:30 22:41 22:48 23:65 23:102 24:29 "
cat > "$TMP/callee/b.cpp" <<'END'
#include <vector>
#include <string>
#include <utility>
template <class V> struct T {
  std::vector<std::pair<std::string, V>> items_;
  std::vector<int> ints_;
  V* p(int i) { return &items_[i].second; }
  int q(int i) { return ints_[i]; }
  int w(std::vector<V>& v, int i) { v[i] = V(); ints_[i] += 1; v[i](1); return v[i] == v[0]; }
  auto it(typename std::vector<V>::iterator a) { return a == a ? *a : a[1]; }
};
template <class V> int f(std::vector<V>& v, std::vector<int>& u, int i) { auto self = [](auto& s, int) {}; self(self, 0); return u[i] + v[i] + u.at(0); }
struct F { int operator()(int) { return 0; } int operator[](int) { return 0; } };
int use(std::vector<F>& fs, std::vector<int>& u) { T<int> t; t.p(0); t.q(0); T<F> g; g.p(0); g.q(0); return f(u, u, 0); }
END
out=$("$BIN" --semantic --checks='-*,llvmlibc-callee-namespace' "$TMP/callee/b.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "libs: callee lines of b.cpp" "$got" "7:25 8:30 9:54 12:108 12:131 12:137 14:109 "
cat > "$TMP/callee/c.cpp" <<'END'
#include <map>
#include <algorithm>
#include <vector>
double bits(double x) { return x; }
template <int O> struct F { double e(double x, double y) { return bits(x + y); } };
struct B { B(int (*f)(int)) {} };
template <class E> struct S : B { S() : B(&run) {} static int run(int) { return 0; } E e; };
bool gm(int, int);
void g(std::map<int, int>& m, std::vector<std::pair<int,int>>& v, int name) { std::find_if(m.begin(), m.end(), [&](const auto& kv) { return kv.first == name || gm(kv.second, name); }); }
void h(std::vector<int>& seen, int x) { auto f = [&](auto& s) { if (seen[x]) return; seen[x] = 1; }; f(f); }
namespace std { struct Ep { void add() noexcept; }; }
extern "C" void __eh_pin(void*);
static bool have_hooks() { return true; }
void std::Ep::add() noexcept { __eh_pin(nullptr); if (have_hooks()) bits(1); }
int use() { F<1> f; S<int> s; return f.e(1, 2); }
struct D { int v = gi(); static int gi(); }; D dd;
END
out=$("$BIN" --semantic --checks='-*,llvmlibc-callee-namespace' "$TMP/callee/c.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "libs: callee lines of c.cpp" "$got" "5:67 7:44 9:79 9:161 10:73 10:90 10:103 14:32 14:55 14:69 16:20 "
cat > "$TMP/callee/d.cpp" <<'END'
double bits(double x) { return x; }
int gi(int x) { return x; }
struct V { virtual double e(double x, double y) = 0; };
template <int O> struct F final : V { double e(double x, double y) override { return bits(x + y); } };
struct B { B(int (*f)(int)) {} };
template <class E> struct S : B { S() : B(&run) {} static int run(int) { return 0; } E e; int q() { return gi(1); } };
template <int O> static int apply(int r) { return r; }
template <class E> struct T { E e; int q(int r) { return apply<1>(r) + gi(e); } int w(int r) { return apply<sizeof(E)>(r); } };
V* use() { S<int> s; T<int> t; t.q(1); return new F<1>(); }
END
out=$("$BIN" --semantic --checks='-*,llvmlibc-callee-namespace' "$TMP/callee/d.cpp" -- -std=c++17 2>&1) || true
got=$(sed -n 's/^.*\.cpp:\([0-9]*:[0-9]*\): warning:.*$/\1/p' <<<"$out" | sort -u -t: -k1,1n -k2,2n | tr '\n' ' ')
assert_eq "libs: callee lines of d.cpp" "$got" "4:86 6:44 6:108 8:58 8:72 "
