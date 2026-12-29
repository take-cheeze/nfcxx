# audit1: the checks up to hicpp- that the per-check audit repaired. The
# fixtures are the audit's; every expected line:column and message is
# clang-tidy 23's.
# $1 check, $2 file, rest: edg-tidy options before `--`, then compiler flags
audit1_run() {
  local check="$1" file="$2"; shift 2
  "$BIN" --semantic --checks="-*,$check" "$@" 2>/dev/null |
    sed -n "s|^.*/$file:\([0-9]*:[0-9]*\): warning: \(.*\) \[[^]]*\]\$|\1 \2|p" | LC_ALL=C sort
}
mkdir -p "$TMP/audit1"
cat > "$TMP/audit1/android-cloexec-accept4.cpp" <<'AUDIT1_EOF'
#define _GNU_SOURCE 1
#include <sys/socket.h>
void f(int s, struct sockaddr *a, socklen_t *l, int fl) {
  accept4(s, a, l, SOCK_NONBLOCK);
  accept4(s, a, l, 0);
  accept4(s, a, l, SOCK_CLOEXEC);
  accept4(s, a, l, SOCK_NONBLOCK | SOCK_CLOEXEC);
  accept4(s, a, l, fl);
}
AUDIT1_EOF
cat > "$TMP/audit1/android-cloexec-accept4.expected" <<'AUDIT1_EOF'
5:21 'accept4' should use SOCK_CLOEXEC where possible
AUDIT1_EOF
assert_eq "audit1 android-cloexec-accept4" \
  "$(audit1_run android-cloexec-accept4 android-cloexec-accept4.cpp "$TMP/audit1/android-cloexec-accept4.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/android-cloexec-accept4.expected")"

cat > "$TMP/audit1/android-cloexec-epoll-create1.cpp" <<'AUDIT1_EOF'
#include <sys/epoll.h>
void f(int fl) {
  epoll_create1(0);
  epoll_create1(EPOLL_CLOEXEC);
  epoll_create1(fl);
}
AUDIT1_EOF
cat > "$TMP/audit1/android-cloexec-epoll-create1.expected" <<'AUDIT1_EOF'
3:18 'epoll_create1' should use EPOLL_CLOEXEC where possible
AUDIT1_EOF
assert_eq "audit1 android-cloexec-epoll-create1" \
  "$(audit1_run android-cloexec-epoll-create1 android-cloexec-epoll-create1.cpp "$TMP/audit1/android-cloexec-epoll-create1.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/android-cloexec-epoll-create1.expected")"

cat > "$TMP/audit1/android-cloexec-inotify-init1.cpp" <<'AUDIT1_EOF'
#include <sys/inotify.h>
void f() {
  inotify_init1(IN_NONBLOCK);
  inotify_init1(0);
  inotify_init1(IN_CLOEXEC);
  inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
}
AUDIT1_EOF
cat > "$TMP/audit1/android-cloexec-inotify-init1.expected" <<'AUDIT1_EOF'
4:18 'inotify_init1' should use IN_CLOEXEC where possible
AUDIT1_EOF
assert_eq "audit1 android-cloexec-inotify-init1" \
  "$(audit1_run android-cloexec-inotify-init1 android-cloexec-inotify-init1.cpp "$TMP/audit1/android-cloexec-inotify-init1.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/android-cloexec-inotify-init1.expected")"

cat > "$TMP/audit1/android-cloexec-open.cpp" <<'AUDIT1_EOF'
#include <fcntl.h>
void f(int d) {
  open("a", O_RDWR);
  open("a", O_CREAT | O_WRONLY, 0600);
  openat(d, "a", O_RDONLY);
  open("a", O_RDONLY | O_CLOEXEC);
  openat(d, "a", O_CLOEXEC);
  open64("a", O_RDONLY);
}
AUDIT1_EOF
cat > "$TMP/audit1/android-cloexec-open.expected" <<'AUDIT1_EOF'
3:19 'open' should use O_CLOEXEC where possible
4:31 'open' should use O_CLOEXEC where possible
5:26 'openat' should use O_CLOEXEC where possible
8:23 'open64' should use O_CLOEXEC where possible
AUDIT1_EOF
assert_eq "audit1 android-cloexec-open" \
  "$(audit1_run android-cloexec-open android-cloexec-open.cpp "$TMP/audit1/android-cloexec-open.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/android-cloexec-open.expected")"

cat > "$TMP/audit1/android-cloexec-socket.cpp" <<'AUDIT1_EOF'
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_NONBLOCK 04000
#define SOCK_CLOEXEC 02000000
extern "C" int socket(int, int, int);
void f() {
  socket(AF_INET, SOCK_STREAM, 0);
  socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
  socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
}
AUDIT1_EOF
cat > "$TMP/audit1/android-cloexec-socket.expected" <<'AUDIT1_EOF'
8:30 'socket' should use SOCK_CLOEXEC where possible
9:45 'socket' should use SOCK_CLOEXEC where possible
AUDIT1_EOF
assert_eq "audit1 android-cloexec-socket" \
  "$(audit1_run android-cloexec-socket android-cloexec-socket.cpp "$TMP/audit1/android-cloexec-socket.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/android-cloexec-socket.expected")"

cat > "$TMP/audit1/bugprone-assignment-in-if-condition.cpp" <<'AUDIT1_EOF'
int g();
void f(int a, int b) {
  if (a = 1) {}
  if ((a = g()) != 0) {}
  if (b && (a = 2)) {}
  if (a == 1) {} else if (a = 3) {}
  while (a = g()) {}
  if (int c = g()) {}
  if (a += 2) {}
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-assignment-in-if-condition.expected" <<'AUDIT1_EOF'
3:9 an assignment within an 'if' condition is bug-prone
4:10 an assignment within an 'if' condition is bug-prone
5:15 an assignment within an 'if' condition is bug-prone
6:29 an assignment within an 'if' condition is bug-prone
9:9 an assignment within an 'if' condition is bug-prone
AUDIT1_EOF
assert_eq "audit1 bugprone-assignment-in-if-condition" \
  "$(audit1_run bugprone-assignment-in-if-condition bugprone-assignment-in-if-condition.cpp "$TMP/audit1/bugprone-assignment-in-if-condition.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-assignment-in-if-condition.expected")"

cat > "$TMP/audit1/bugprone-assignment-in-selection-statement.cpp" <<'AUDIT1_EOF'
int g();
void f(int a, int b) {
  if (a = 1) {}
  if ((a = g())) {}
  if ((a = g()) != 0) {}
  while (a = g()) {}
  do {} while (a = g());
  for (;a = g();) {}
  int c = (a = g()) ? 1 : 2;
  c = a && (b = 1);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-assignment-in-selection-statement.expected" <<'AUDIT1_EOF'
10:15 assignment within operand of a logical operator may indicate programmer error
3:9 assignment within condition of 'if' statement may indicate programmer error
6:12 assignment within condition of a loop may indicate programmer error
7:18 assignment within condition of a loop may indicate programmer error
8:11 assignment within condition of a loop may indicate programmer error
9:14 assignment within condition of a ternary operator may indicate programmer error
AUDIT1_EOF
assert_eq "audit1 bugprone-assignment-in-selection-statement" \
  "$(audit1_run bugprone-assignment-in-selection-statement bugprone-assignment-in-selection-statement.cpp "$TMP/audit1/bugprone-assignment-in-selection-statement.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-assignment-in-selection-statement.expected")"

cat > "$TMP/audit1/bugprone-bad-signal-to-kill-thread.cpp" <<'AUDIT1_EOF'
#include <pthread.h>
#include <signal.h>
void f(pthread_t t) {
  pthread_kill(t, SIGTERM);
  pthread_kill(t, SIGINT);
  pthread_kill(t, 15);
  pthread_kill(t, 0);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-bad-signal-to-kill-thread.expected" <<'AUDIT1_EOF'
4:3 thread should not be terminated by raising the 'SIGTERM' signal
6:3 thread should not be terminated by raising the 'SIGTERM' signal
AUDIT1_EOF
assert_eq "audit1 bugprone-bad-signal-to-kill-thread" \
  "$(audit1_run bugprone-bad-signal-to-kill-thread bugprone-bad-signal-to-kill-thread.cpp "$TMP/audit1/bugprone-bad-signal-to-kill-thread.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-bad-signal-to-kill-thread.expected")"

cat > "$TMP/audit1/bugprone-casting-through-void.cpp" <<'AUDIT1_EOF'
void f(int *i, const char *c) {
  float *a = static_cast<float *>(static_cast<void *>(i));
  float *b = reinterpret_cast<float *>(static_cast<void *>(i));
  float *d = (float *)(void *)i;
  float *e = static_cast<float *>((void *)i);
  auto g = static_cast<const float *>(static_cast<const void *>(c));
  void *v = i;
  float *h = static_cast<float *>(v);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-casting-through-void.expected" <<'AUDIT1_EOF'
2:35 do not cast 'int *' to 'float *' through 'void *'; use reinterpret_cast instead
3:40 do not cast 'int *' to 'float *' through 'void *'; use reinterpret_cast instead
4:23 do not cast 'int *' to 'float *' through 'void *'; use reinterpret_cast instead
5:35 do not cast 'int *' to 'float *' through 'void *'; use reinterpret_cast instead
6:39 do not cast 'const char *' to 'const float *' through 'const void *'; use reinterpret_cast instead
AUDIT1_EOF
assert_eq "audit1 bugprone-casting-through-void" \
  "$(audit1_run bugprone-casting-through-void bugprone-casting-through-void.cpp "$TMP/audit1/bugprone-casting-through-void.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-casting-through-void.expected")"

cat > "$TMP/audit1/bugprone-command-processor.cpp" <<'AUDIT1_EOF'
#include <stdlib.h>
#include <stdio.h>
void f(const char *c) {
  system("ls");
  popen(c, "r");
  system(nullptr);
  system(0);
  int (*p)(const char *) = system;
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-command-processor.expected" <<'AUDIT1_EOF'
4:3 calling 'system' uses a command processor
5:3 calling 'popen' uses a command processor
AUDIT1_EOF
assert_eq "audit1 bugprone-command-processor" \
  "$(audit1_run bugprone-command-processor bugprone-command-processor.cpp "$TMP/audit1/bugprone-command-processor.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-command-processor.expected")"

cat > "$TMP/audit1/bugprone-dangling-handle.cpp" <<'AUDIT1_EOF'
#include <string>
#include <string_view>
#include <vector>
std::string make();
std::string_view g() { std::string s; return s; }
std::string_view h() { return make(); }
void f(std::vector<std::string_view> &v, std::string s) {
  std::string_view a = make();
  std::string_view b = s;
  a = make();
  v.push_back(make());
  std::string_view c = std::string("x");
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-dangling-handle.expected" <<'AUDIT1_EOF'
10:3 std::basic_string_view outlives its value
11:3 std::basic_string_view outlives its value
12:24 std::basic_string_view outlives its value
5:39 std::basic_string_view outlives its value
6:24 std::basic_string_view outlives its value
8:24 std::basic_string_view outlives its value
AUDIT1_EOF
assert_eq "audit1 bugprone-dangling-handle" \
  "$(audit1_run bugprone-dangling-handle bugprone-dangling-handle.cpp "$TMP/audit1/bugprone-dangling-handle.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-dangling-handle.expected")"

cat > "$TMP/audit1/bugprone-exception-copy-constructor-throws.cpp" <<'AUDIT1_EOF'
struct A { A(); A(const A &) noexcept(false); };
struct B { B(); B(const B &) noexcept; };
void f() { throw A(); }
void g() { throw B(); }
void h(const A &a) { throw a; }
void k() { try { f(); } catch (A a) {} catch (const B &b) {} }
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-exception-copy-constructor-throws.expected" <<'AUDIT1_EOF'
5:28 thrown exception type is not nothrow copy constructible
AUDIT1_EOF
assert_eq "audit1 bugprone-exception-copy-constructor-throws" \
  "$(audit1_run bugprone-exception-copy-constructor-throws bugprone-exception-copy-constructor-throws.cpp "$TMP/audit1/bugprone-exception-copy-constructor-throws.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-exception-copy-constructor-throws.expected")"

cat > "$TMP/audit1/bugprone-inaccurate-erase.cpp" <<'AUDIT1_EOF'
#include <algorithm>
#include <vector>
void f(std::vector<int> v, std::vector<int> *p) {
  v.erase(std::remove(v.begin(), v.end(), 1));
  v.erase(std::remove_if(v.begin(), v.end(), [](int){return true;}));
  p->erase(std::unique(p->begin(), p->end()));
  v.erase(std::remove(v.begin(), v.end(), 1), v.end());
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-inaccurate-erase.expected" <<'AUDIT1_EOF'
4:3 this call will remove at most one item even when multiple items should be removed
5:3 this call will remove at most one item even when multiple items should be removed
6:3 this call will remove at most one item even when multiple items should be removed
AUDIT1_EOF
assert_eq "audit1 bugprone-inaccurate-erase" \
  "$(audit1_run bugprone-inaccurate-erase bugprone-inaccurate-erase.cpp "$TMP/audit1/bugprone-inaccurate-erase.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-inaccurate-erase.expected")"

cat > "$TMP/audit1/bugprone-inc-dec-in-conditions.cpp" <<'AUDIT1_EOF'
void f(int i, int *a) {
  if (i++ < 5 && i > 2) {}
  if (--i > 0 || a[i]) {}
  while (a[i++] && i < 3) {}
  if (i++) {}
  if (a[i] && a[0]++) {}
  int x = (i++ && i) ? 1 : 0;
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-inc-dec-in-conditions.expected" <<'AUDIT1_EOF'
2:8 incrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
3:7 decrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
4:13 incrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
7:13 incrementing and referencing a variable in a complex condition can cause unintended side-effects due to C++'s order of evaluation, consider moving the modification outside of the condition to avoid misunderstandings
AUDIT1_EOF
assert_eq "audit1 bugprone-inc-dec-in-conditions" \
  "$(audit1_run bugprone-inc-dec-in-conditions bugprone-inc-dec-in-conditions.cpp "$TMP/audit1/bugprone-inc-dec-in-conditions.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-inc-dec-in-conditions.expected")"

cat > "$TMP/audit1/bugprone-incorrect-roundings.cpp" <<'AUDIT1_EOF'
void f(double d, float g) {
  int a = (int)(d + 0.5);
  int b = static_cast<int>(g + 0.5f);
  long c = d + 0.5;
  int e = (int)(0.5 + d);
  int h = d - 0.5;
  int i = (int)(d + 0.6);
  double k = d + 0.5;
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-incorrect-roundings.expected" <<'AUDIT1_EOF'
2:16 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
3:28 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
4:12 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
5:16 casting (double + 0.5) to integer leads to incorrect rounding; consider using lround (#include <cmath>) instead
AUDIT1_EOF
assert_eq "audit1 bugprone-incorrect-roundings" \
  "$(audit1_run bugprone-incorrect-roundings bugprone-incorrect-roundings.cpp "$TMP/audit1/bugprone-incorrect-roundings.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-incorrect-roundings.expected")"

cat > "$TMP/audit1/bugprone-lambda-function-name.cpp" <<'AUDIT1_EOF'
void g(const char *);
#define LOG() g(__func__)
void f() {
  [] { g(__func__); }();
  [] { g(__FUNCTION__); }();
  [] { LOG(); }();
  g(__func__);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-lambda-function-name.expected" <<'AUDIT1_EOF'
4:10 inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly
5:10 inside a lambda, '__FUNCTION__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly
6:8 inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly
AUDIT1_EOF
assert_eq "audit1 bugprone-lambda-function-name" \
  "$(audit1_run bugprone-lambda-function-name bugprone-lambda-function-name.cpp "$TMP/audit1/bugprone-lambda-function-name.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-lambda-function-name.expected")"

cat > "$TMP/audit1/bugprone-macro-repeated-side-effects.c" <<'AUDIT1_EOF'
#define M(a) ((a) + (a))
#define N(a) ((a) ? (a) : 0)
#define O(a) ((a) * 2)
int g(void);
void f(int x, int y) {
  M(x++);
  N(y--);
  O(x++);
  M(g());
  M(x += 2);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-macro-repeated-side-effects.expected" <<'AUDIT1_EOF'
6:5 side effects in the 1st macro argument 'a' are repeated in macro expansion
7:5 side effects in the 1st macro argument 'a' are repeated in macro expansion
AUDIT1_EOF
assert_eq "audit1 bugprone-macro-repeated-side-effects" \
  "$(audit1_run bugprone-macro-repeated-side-effects bugprone-macro-repeated-side-effects.c "$TMP/audit1/bugprone-macro-repeated-side-effects.c" -- -std=gnu11)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-macro-repeated-side-effects.expected")"

cat > "$TMP/audit1/bugprone-multiple-statement-macro.cpp" <<'AUDIT1_EOF'
#define M(x) x++; x++
#define N(x) do { x++; x++; } while (0)
void f(int c, int x) {
  if (c)
    M(x);
  while (c)
    M(x);
  for (;c;) M(x);
  if (c) N(x);
  M(x);
  if (c) { M(x); }
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-multiple-statement-macro.expected" <<'AUDIT1_EOF'
5:5 multiple statement macro used without braces; some statements will be unconditionally executed
7:5 multiple statement macro used without braces; some statements will be unconditionally executed
8:13 multiple statement macro used without braces; some statements will be unconditionally executed
AUDIT1_EOF
assert_eq "audit1 bugprone-multiple-statement-macro" \
  "$(audit1_run bugprone-multiple-statement-macro bugprone-multiple-statement-macro.cpp "$TMP/audit1/bugprone-multiple-statement-macro.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-multiple-statement-macro.expected")"

cat > "$TMP/audit1/bugprone-posix-return.cpp" <<'AUDIT1_EOF'
#include <pthread.h>
#include <fcntl.h>
#include <stdlib.h>
void f(pthread_t t) {
  if (posix_fadvise(0, 0, 0, 0) < 0) {}
  if (pthread_create(&t, 0, 0, 0) < 0) {}
  if (posix_fadvise(0, 0, 0, 0) >= 0) {}
  if (pthread_join(t, 0) == -1) {}
  if (posix_memalign(0, 0, 0) > 0) {}
  if (pthread_join(t, 0) == 0) {}
  if (0 > pthread_join(t, 0)) {}
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-posix-return.expected" <<'AUDIT1_EOF'
11:9 the comparison always evaluates to false because pthread_join always returns non-negative values
5:33 the comparison always evaluates to false because posix_fadvise always returns non-negative values
6:35 the comparison always evaluates to false because pthread_create always returns non-negative values
7:33 the comparison always evaluates to true because posix_fadvise always returns non-negative values
8:26 pthread_join only returns non-negative values
AUDIT1_EOF
assert_eq "audit1 bugprone-posix-return" \
  "$(audit1_run bugprone-posix-return bugprone-posix-return.cpp "$TMP/audit1/bugprone-posix-return.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-posix-return.expected")"

cat > "$TMP/audit1/bugprone-random-generator-seed.cpp" <<'AUDIT1_EOF'
#include <random>
#include <cstdlib>
#include <ctime>
void f(unsigned u) {
  std::mt19937 a;
  std::mt19937 b(1);
  std::mt19937 c(std::time(nullptr));
  std::default_random_engine d;
  d.seed();
  d.seed(5);
  srand(1);
  srand(time(0));
  std::mt19937_64 e{42};
  std::random_device rd; std::mt19937 g(rd());
  std::mt19937 h(u);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-random-generator-seed.expected" <<'AUDIT1_EOF'
10:5 random number generator seeded with a constant value will generate a predictable sequence of values
11:3 random number generator seeded with a constant value will generate a predictable sequence of values
12:3 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
13:19 random number generator seeded with a constant value will generate a predictable sequence of values
5:16 random number generator seeded with a default argument will generate a predictable sequence of values
6:16 random number generator seeded with a constant value will generate a predictable sequence of values
7:16 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
8:30 random number generator seeded with a default argument will generate a predictable sequence of values
9:5 random number generator seeded with a default argument will generate a predictable sequence of values
AUDIT1_EOF
assert_eq "audit1 bugprone-random-generator-seed" \
  "$(audit1_run bugprone-random-generator-seed bugprone-random-generator-seed.cpp "$TMP/audit1/bugprone-random-generator-seed.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-random-generator-seed.expected")"

cat > "$TMP/audit1/bugprone-redundant-branch-condition.cpp" <<'AUDIT1_EOF'
void g(); void h(bool &);
void f(bool a, bool b) {
  if (a) { if (a) g(); }
  if (a) { g(); if (a) g(); }
  if (a) { if (a && b) g(); }
  if (a) { h(a); if (a) g(); }
  if (a) { if (b || a) g(); }
  if (b) { while (b) { if (b) g(); b = false; } }
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-redundant-branch-condition.expected" <<'AUDIT1_EOF'
3:12 redundant condition 'a'
4:17 redundant condition 'a'
5:12 redundant condition 'a'
7:12 redundant condition 'a'
8:24 redundant condition 'b'
AUDIT1_EOF
assert_eq "audit1 bugprone-redundant-branch-condition" \
  "$(audit1_run bugprone-redundant-branch-condition bugprone-redundant-branch-condition.cpp "$TMP/audit1/bugprone-redundant-branch-condition.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-redundant-branch-condition.expected")"

cat > "$TMP/audit1/bugprone-return-const-ref-from-parameter.cpp" <<'AUDIT1_EOF'
struct S {};
const S &a(const S &s) { return s; }
const int &b(const int &x, const int &y) { return x > y ? x : y; }
S c(const S &s) { return s; }
const S &d(S &s) { return s; }
struct T { const T &m(const T &t) { return t; } };
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-return-const-ref-from-parameter.expected" <<'AUDIT1_EOF'
2:33 returning a constant reference parameter may cause use-after-free when the parameter is constructed from a temporary
3:59 returning a constant reference parameter may cause use-after-free when the parameter is constructed from a temporary
3:63 returning a constant reference parameter may cause use-after-free when the parameter is constructed from a temporary
6:44 returning a constant reference parameter may cause use-after-free when the parameter is constructed from a temporary
AUDIT1_EOF
assert_eq "audit1 bugprone-return-const-ref-from-parameter" \
  "$(audit1_run bugprone-return-const-ref-from-parameter bugprone-return-const-ref-from-parameter.cpp "$TMP/audit1/bugprone-return-const-ref-from-parameter.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-return-const-ref-from-parameter.expected")"

cat > "$TMP/audit1/bugprone-signal-handler.cpp" <<'AUDIT1_EOF'
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
void h1(int) { printf("x"); }
static void helper() { malloc(1); }
void h2(int) { helper(); }
void h3(int) { abort(); }
void h4(int) { _exit(1); }
void f() {
  signal(SIGINT, h1);
  signal(SIGTERM, h2);
  signal(SIGABRT, h3);
  signal(SIGHUP, h4);
  signal(SIGQUIT, SIG_IGN);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-signal-handler.expected" <<'AUDIT1_EOF'
11:18 functions without C linkage are not allowed as signal handler (until C++17)
12:19 functions without C linkage are not allowed as signal handler (until C++17)
13:19 functions without C linkage are not allowed as signal handler (until C++17)
14:18 functions without C linkage are not allowed as signal handler (until C++17)
AUDIT1_EOF
assert_eq "audit1 bugprone-signal-handler" \
  "$(audit1_run bugprone-signal-handler bugprone-signal-handler.cpp "$TMP/audit1/bugprone-signal-handler.cpp" -- -std=c++14)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-signal-handler.expected")"

cat > "$TMP/audit1/bugprone-standalone-empty.cpp" <<'AUDIT1_EOF'
#include <vector>
#include <string>
void f(std::vector<int> v, std::string s) {
  v.empty();
  s.empty();
  std::empty(v);
  bool b = v.empty();
  if (s.empty()) {}
  (void)v.empty();
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-standalone-empty.expected" <<'AUDIT1_EOF'
4:3 ignoring the result of 'empty()'
5:3 ignoring the result of 'empty()'
6:3 ignoring the result of 'std::empty'
AUDIT1_EOF
assert_eq "audit1 bugprone-standalone-empty" \
  "$(audit1_run bugprone-standalone-empty bugprone-standalone-empty.cpp "$TMP/audit1/bugprone-standalone-empty.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-standalone-empty.expected")"

cat > "$TMP/audit1/bugprone-string-integer-assignment.cpp" <<'AUDIT1_EOF'
#include <string>
void f(std::string s, int i, char c, std::wstring w) {
  s = 1;
  s += i;
  s = 'a';
  s = static_cast<char>(i);
  s += c;
  w = i;
  s = i + c;
  s += 5 + 1;
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-string-integer-assignment.expected" <<'AUDIT1_EOF'
10:8 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
3:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
4:8 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
8:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
9:7 an integer is interpreted as a character code when assigning it to a string; if this is intended, cast the integer to the appropriate character type; if you want a string representation, use the appropriate conversion facility
AUDIT1_EOF
assert_eq "audit1 bugprone-string-integer-assignment" \
  "$(audit1_run bugprone-string-integer-assignment bugprone-string-integer-assignment.cpp "$TMP/audit1/bugprone-string-integer-assignment.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-string-integer-assignment.expected")"

cat > "$TMP/audit1/bugprone-suspicious-include.h" <<'AUDIT1_EOF'
#include "a.cpp"
#include "b.cc"
#include <c.c>
#include "d.cxx"
#include "e.h"
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-suspicious-include.expected" <<'AUDIT1_EOF'
1:11 suspicious #include of file with '.cpp' extension
2:11 suspicious #include of file with '.cc' extension
3:11 suspicious #include of file with '.c' extension
4:11 suspicious #include of file with '.cxx' extension
AUDIT1_EOF
assert_eq "audit1 bugprone-suspicious-include" \
  "$(audit1_run bugprone-suspicious-include bugprone-suspicious-include.h "$TMP/audit1/bugprone-suspicious-include.h" -- -xc++ -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-suspicious-include.expected")"

cat > "$TMP/audit1/bugprone-throw-keyword-missing.cpp" <<'AUDIT1_EOF'
#include <stdexcept>
struct FooException {};
struct Bar {};
void f(int x) {
  if (x) std::runtime_error("x");
  FooException();
  Bar();
  std::logic_error e("y");
  throw FooException();
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-throw-keyword-missing.expected" <<'AUDIT1_EOF'
5:10 suspicious exception object created but not thrown; did you mean 'throw runtime_error'?
6:3 suspicious exception object created but not thrown; did you mean 'throw FooException'?
AUDIT1_EOF
assert_eq "audit1 bugprone-throw-keyword-missing" \
  "$(audit1_run bugprone-throw-keyword-missing bugprone-throw-keyword-missing.cpp "$TMP/audit1/bugprone-throw-keyword-missing.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-throw-keyword-missing.expected")"

cat > "$TMP/audit1/bugprone-unused-return-value.cpp" <<'AUDIT1_EOF'
#include <vector>
#include <algorithm>
#include <future>
#include <memory>
#include <cstdio>
void f(std::vector<int> v, std::unique_ptr<int> p) {
  std::remove(v.begin(), v.end(), 1);
  std::unique(v.begin(), v.end());
  v.empty();
  std::async([]{});
  p.release();
  (void)p.release();
  int *q = p.release();
  std::find(v.begin(), v.end(), 1);
  fopen("a", "r");
  std::begin(v);
}
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-unused-return-value.expected" <<'AUDIT1_EOF'
10:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
11:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
12:9 the value returned by this function should not be disregarded; neglecting it may lead to errors
14:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
7:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
8:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
9:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
AUDIT1_EOF
assert_eq "audit1 bugprone-unused-return-value" \
  "$(audit1_run bugprone-unused-return-value bugprone-unused-return-value.cpp "$TMP/audit1/bugprone-unused-return-value.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-unused-return-value.expected")"

cat > "$TMP/audit1/bugprone-virtual-near-miss.cpp" <<'AUDIT1_EOF'
struct B { virtual void func(int); virtual B *clone(); };
struct D : B { void funk(int); void func2(int); B *cloned(); void func(double); };
AUDIT1_EOF
cat > "$TMP/audit1/bugprone-virtual-near-miss.expected" <<'AUDIT1_EOF'
2:16 method 'D::funk' has a similar name and the same signature as virtual method 'B::func'; did you mean to override it?
2:32 method 'D::func2' has a similar name and the same signature as virtual method 'B::func'; did you mean to override it?
2:49 method 'D::cloned' has a similar name and the same signature as virtual method 'B::clone'; did you mean to override it?
AUDIT1_EOF
assert_eq "audit1 bugprone-virtual-near-miss" \
  "$(audit1_run bugprone-virtual-near-miss bugprone-virtual-near-miss.cpp "$TMP/audit1/bugprone-virtual-near-miss.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/bugprone-virtual-near-miss.expected")"

cat > "$TMP/audit1/cert-arr39-c.cpp" <<'AUDIT1_EOF'
#include <string.h>
#include <stddef.h>
struct S { int a, b; };
void f(S *p, int *q, int n) {
  p + sizeof(S);
  q + sizeof(int);
  q += sizeof(q);
  S *r = p + offsetof(S, b);
  q - n;
  p + n * sizeof(S);
  int d = (p - p) / sizeof(S);
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-arr39-c.expected" <<'AUDIT1_EOF'
10:5 suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator
11:21 suspicious usage of 'sizeof(...)' in pointer arithmetic
5:5 suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator
6:5 suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator
7:5 suspicious usage of 'sizeof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+=' operator
8:12 suspicious usage of 'offsetof(...)' in pointer arithmetic; this scaled value will be scaled again by the '+' operator
AUDIT1_EOF
assert_eq "audit1 cert-arr39-c" \
  "$(audit1_run cert-arr39-c cert-arr39-c.cpp "$TMP/audit1/cert-arr39-c.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-arr39-c.expected")"

cat > "$TMP/audit1/cert-env33-c.cpp" <<'AUDIT1_EOF'
#include <stdlib.h>
#include <stdio.h>
void f(const char *c) {
  system("ls");
  popen(c, "r");
  system(nullptr);
  system(0);
  int (*p)(const char *) = system;
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-env33-c.expected" <<'AUDIT1_EOF'
4:3 calling 'system' uses a command processor
5:3 calling 'popen' uses a command processor
AUDIT1_EOF
assert_eq "audit1 cert-env33-c" \
  "$(audit1_run cert-env33-c cert-env33-c.cpp "$TMP/audit1/cert-env33-c.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-env33-c.expected")"

cat > "$TMP/audit1/cert-err33-c.cpp" <<'AUDIT1_EOF'
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
void f(FILE *fp, char *b) {
  fopen("a", "r");
  malloc(1);
  fclose(fp);
  fread(b, 1, 1, fp);
  snprintf(b, 1, "x");
  time(0);
  (void)fclose(fp);
  printf("x");
  int r = fclose(fp);
  memcpy(b, b, 1);
  fputs("a", fp);
  fseek(fp, 0, 0);
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-err33-c.expected" <<'AUDIT1_EOF'
10:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
11:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
16:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
17:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
6:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
7:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
8:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
9:3 the value returned by this function should not be disregarded; neglecting it may lead to errors
AUDIT1_EOF
assert_eq "audit1 cert-err33-c" \
  "$(audit1_run cert-err33-c cert-err33-c.cpp "$TMP/audit1/cert-err33-c.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-err33-c.expected")"

cat > "$TMP/audit1/cert-err60-cpp.cpp" <<'AUDIT1_EOF'
struct A { A(); A(const A &) noexcept(false); };
struct B { B(); B(const B &) noexcept; };
void f() { throw A(); }
void g() { throw B(); }
void h(const A &a) { throw a; }
void k() { try { f(); } catch (A a) {} catch (const B &b) {} }
AUDIT1_EOF
cat > "$TMP/audit1/cert-err60-cpp.expected" <<'AUDIT1_EOF'
5:28 thrown exception type is not nothrow copy constructible
AUDIT1_EOF
assert_eq "audit1 cert-err60-cpp" \
  "$(audit1_run cert-err60-cpp cert-err60-cpp.cpp "$TMP/audit1/cert-err60-cpp.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-err60-cpp.expected")"

cat > "$TMP/audit1/cert-exp45-c.cpp" <<'AUDIT1_EOF'
int g();
void f(int a) {
  if (a = 1) {}
  if ((a = g())) {}
  if ((a = g()) != 0) {}
  while (a = g()) {}
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-exp45-c.expected" <<'AUDIT1_EOF'
3:9 assignment within condition of 'if' statement may indicate programmer error
6:12 assignment within condition of a loop may indicate programmer error
AUDIT1_EOF
assert_eq "audit1 cert-exp45-c" \
  "$(audit1_run cert-exp45-c cert-exp45-c.cpp "$TMP/audit1/cert-exp45-c.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-exp45-c.expected")"

cat > "$TMP/audit1/cert-msc32-c.cpp" <<'AUDIT1_EOF'
#include <random>
#include <cstdlib>
#include <ctime>
void f(unsigned u) {
  std::mt19937 a;
  std::mt19937 b(1);
  std::mt19937 c(std::time(nullptr));
  std::default_random_engine d;
  d.seed();
  d.seed(5);
  srand(1);
  srand(time(0));
  std::mt19937_64 e{42};
  std::random_device rd; std::mt19937 g(rd());
  std::mt19937 h(u);
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-msc32-c.expected" <<'AUDIT1_EOF'
10:5 random number generator seeded with a constant value will generate a predictable sequence of values
11:3 random number generator seeded with a constant value will generate a predictable sequence of values
12:3 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
13:19 random number generator seeded with a constant value will generate a predictable sequence of values
5:16 random number generator seeded with a default argument will generate a predictable sequence of values
6:16 random number generator seeded with a constant value will generate a predictable sequence of values
7:16 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
8:30 random number generator seeded with a default argument will generate a predictable sequence of values
9:5 random number generator seeded with a default argument will generate a predictable sequence of values
AUDIT1_EOF
assert_eq "audit1 cert-msc32-c" \
  "$(audit1_run cert-msc32-c cert-msc32-c.cpp "$TMP/audit1/cert-msc32-c.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-msc32-c.expected")"

cat > "$TMP/audit1/cert-msc51-cpp.cpp" <<'AUDIT1_EOF'
#include <random>
#include <cstdlib>
#include <ctime>
void f(unsigned u) {
  std::mt19937 a;
  std::mt19937 b(1);
  std::mt19937 c(std::time(nullptr));
  std::default_random_engine d;
  d.seed();
  d.seed(5);
  srand(1);
  srand(time(0));
  std::mt19937_64 e{42};
  std::random_device rd; std::mt19937 g(rd());
  std::mt19937 h(u);
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-msc51-cpp.expected" <<'AUDIT1_EOF'
10:5 random number generator seeded with a constant value will generate a predictable sequence of values
11:3 random number generator seeded with a constant value will generate a predictable sequence of values
12:3 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
13:19 random number generator seeded with a constant value will generate a predictable sequence of values
5:16 random number generator seeded with a default argument will generate a predictable sequence of values
6:16 random number generator seeded with a constant value will generate a predictable sequence of values
7:16 random number generator seeded with a disallowed source of seed value will generate a predictable sequence of values
8:30 random number generator seeded with a default argument will generate a predictable sequence of values
9:5 random number generator seeded with a default argument will generate a predictable sequence of values
AUDIT1_EOF
assert_eq "audit1 cert-msc51-cpp" \
  "$(audit1_run cert-msc51-cpp cert-msc51-cpp.cpp "$TMP/audit1/cert-msc51-cpp.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-msc51-cpp.expected")"

cat > "$TMP/audit1/cert-msc54-cpp.cpp" <<'AUDIT1_EOF'
#include <csignal>
extern "C" void a(int) {}
void b(int) {}
extern "C" void c(int) { throw 1; }
static void d(int) { try {} catch (...) {} }
void f() {
  std::signal(SIGINT, a);
  std::signal(SIGINT, b);
  std::signal(SIGINT, c);
  std::signal(SIGINT, d);
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-msc54-cpp.expected" <<'AUDIT1_EOF'
10:23 functions without C linkage are not allowed as signal handler (until C++17)
4:26 C++-only construct is not allowed in signal handler (until C++17)
8:23 functions without C linkage are not allowed as signal handler (until C++17)
AUDIT1_EOF
assert_eq "audit1 cert-msc54-cpp" \
  "$(audit1_run cert-msc54-cpp cert-msc54-cpp.cpp "$TMP/audit1/cert-msc54-cpp.cpp" -- -std=c++14)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-msc54-cpp.expected")"

cat > "$TMP/audit1/cert-pos44-c.cpp" <<'AUDIT1_EOF'
#include <pthread.h>
#include <signal.h>
void f(pthread_t t) {
  pthread_kill(t, SIGTERM);
  pthread_kill(t, SIGINT);
  pthread_kill(t, 15);
  pthread_kill(t, 0);
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-pos44-c.expected" <<'AUDIT1_EOF'
4:3 thread should not be terminated by raising the 'SIGTERM' signal
6:3 thread should not be terminated by raising the 'SIGTERM' signal
AUDIT1_EOF
assert_eq "audit1 cert-pos44-c" \
  "$(audit1_run cert-pos44-c cert-pos44-c.cpp "$TMP/audit1/cert-pos44-c.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-pos44-c.expected")"

cat > "$TMP/audit1/cert-sig30-c.cpp" <<'AUDIT1_EOF'
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
void h1(int) { printf("x"); }
static void helper() { malloc(1); }
void h2(int) { helper(); }
void h3(int) { abort(); }
void h4(int) { _exit(1); }
void f() {
  signal(SIGINT, h1);
  signal(SIGTERM, h2);
  signal(SIGABRT, h3);
  signal(SIGHUP, h4);
  signal(SIGQUIT, SIG_IGN);
}
AUDIT1_EOF
cat > "$TMP/audit1/cert-sig30-c.expected" <<'AUDIT1_EOF'
11:18 functions without C linkage are not allowed as signal handler (until C++17)
12:19 functions without C linkage are not allowed as signal handler (until C++17)
13:19 functions without C linkage are not allowed as signal handler (until C++17)
14:18 functions without C linkage are not allowed as signal handler (until C++17)
AUDIT1_EOF
assert_eq "audit1 cert-sig30-c" \
  "$(audit1_run cert-sig30-c cert-sig30-c.cpp "$TMP/audit1/cert-sig30-c.cpp" -- -std=c++14)" \
  "$(LC_ALL=C sort "$TMP/audit1/cert-sig30-c.expected")"

cat > "$TMP/audit1/cppcoreguidelines-pro-type-cstyle-cast.cpp" <<'AUDIT1_EOF'
struct B { virtual void f(); }; struct D : B {}; struct X {};
void f(const int *p, B *b, int i, void *v, D *d) {
  int *a = (int *)p;
  D *x = (D *)b;
  char *c = (char *)&i;
  double e = (double)i;
  int *g = (int *)v;
  X *y = (X *)b;
  B *z = (B *)d;
  (void)i;
}
AUDIT1_EOF
cat > "$TMP/audit1/cppcoreguidelines-pro-type-cstyle-cast.expected" <<'AUDIT1_EOF'
3:12 do not use C-style cast to cast away constness
4:10 do not use C-style cast to downcast from a base to a derived class; use dynamic_cast instead
5:13 do not use C-style cast to convert between unrelated types
7:12 do not use C-style cast to convert between unrelated types
8:10 do not use C-style cast to convert between unrelated types
AUDIT1_EOF
assert_eq "audit1 cppcoreguidelines-pro-type-cstyle-cast" \
  "$(audit1_run cppcoreguidelines-pro-type-cstyle-cast cppcoreguidelines-pro-type-cstyle-cast.cpp "$TMP/audit1/cppcoreguidelines-pro-type-cstyle-cast.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/cppcoreguidelines-pro-type-cstyle-cast.expected")"

cat > "$TMP/audit1/google-build-explicit-make-pair.cpp" <<'AUDIT1_EOF'
#include <utility>
void f(int a) {
  std::make_pair<int, int>(1, 2);
  std::make_pair(a, 2);
  std::make_pair<unsigned>(1u, 2);
  auto p = std::pair<int,int>(1,2);
}
AUDIT1_EOF
cat > "$TMP/audit1/google-build-explicit-make-pair.expected" <<'AUDIT1_EOF'
3:3 for C++11-compatibility, omit template arguments from make_pair
5:3 for C++11-compatibility, omit template arguments from make_pair
AUDIT1_EOF
assert_eq "audit1 google-build-explicit-make-pair" \
  "$(audit1_run google-build-explicit-make-pair google-build-explicit-make-pair.cpp "$TMP/audit1/google-build-explicit-make-pair.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/google-build-explicit-make-pair.expected")"

cat > "$TMP/audit1/google-readability-todo.cpp" <<'AUDIT1_EOF'
// TODO: a
// TODO(x): b
//TODO c
// todo: lower
/* TODO: block */
//   TODO fix
// TODOX
// this TODO: mid
// TODO(x) - d
AUDIT1_EOF
cat > "$TMP/audit1/google-readability-todo.expected" <<'AUDIT1_EOF'
1:1 missing username/bug in TODO
3:1 missing username/bug in TODO
6:1 missing username/bug in TODO
7:1 missing username/bug in TODO
AUDIT1_EOF
assert_eq "audit1 google-readability-todo" \
  "$(audit1_run google-readability-todo google-readability-todo.cpp "$TMP/audit1/google-readability-todo.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/google-readability-todo.expected")"

cat > "$TMP/audit1/google-runtime-operator.cpp" <<'AUDIT1_EOF'
struct A { A *operator&(); void operator&(int); };
struct B {}; B *operator&(B &);
struct C { C operator&(const C &); };
struct D; void g(D &d);
AUDIT1_EOF
cat > "$TMP/audit1/google-runtime-operator.expected" <<'AUDIT1_EOF'
1:12 do not overload unary operator&, it is dangerous.
2:14 do not overload unary operator&, it is dangerous.
AUDIT1_EOF
assert_eq "audit1 google-runtime-operator" \
  "$(audit1_run google-runtime-operator google-runtime-operator.cpp "$TMP/audit1/google-runtime-operator.cpp" -- -std=c++17)" \
  "$(LC_ALL=C sort "$TMP/audit1/google-runtime-operator.expected")"

