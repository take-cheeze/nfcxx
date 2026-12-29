# misc-include-cleaner and google-upgrade-googletest-case. Expected lines are clang-tidy 23's.
echo "=== names: include-cleaner, upgrade-googletest-case ==="

D="$TMP/names"
mkdir -p "$D/gtest"
printf '#pragma once\n#define AMAC(x) (x)\nnamespace n { struct A { int m; }; void fa(); enum E { e0 }; extern int va; }\n' > "$D/a.h"
printf '#pragma once\n#include "a.h"\nstruct B {}; void fb();\n' > "$D/b.h"
printf '#pragma once\nstruct C {};\n' > "$D/c.h"
printf 'int noguard;\n' > "$D/noguard.h"
printf '#pragma once\n#include <cstdio>\n' > "$D/empty.h"
printf '#pragma once\nstruct Own {};\n' > "$D/m.h"
printf '#pragma once\n#include "impl.h"  // IWYU pragma: export\n' > "$D/api.h"
printf '#pragma once\nvoid from_impl();\n' > "$D/impl.h"
printf '#pragma once\n// IWYU pragma: private, include "pub.h"\nvoid from_priv();\n' > "$D/priv.h"
printf '#pragma once\n#include "priv.h"\n' > "$D/pub.h"
cat > "$D/m.cc" <<'EOF'
#include "m.h"
#include "b.h"
#include "c.h"
#include "noguard.h"
#include "empty.h"
#include <vector>
#include <algorithm>
#include <string.h>
#include <unistd.h>
#include <cstdint>
#include <memory>  // IWYU pragma: keep
#include <map>
#include "api.h"
#include "pub.h"
void g(n::A *p) {
  fb(); n::fa(); n::fa(); p->m = AMAC(n::e0) + n::va; from_impl(); from_priv();
  std::string s; std::size_t z = 0; size_t y = std::move(z); ssize_t r = write(1, "", strlen("x"));
  std::unique_ptr<int> u; uint8_t b = 0; printf("x");
}
#if 0
std::set<int> skipped;
#endif
EOF
printf '#include <cstdio>\n#include <cstdlib>\n#include <initializer_list>\n#include <new>\n#include <string>\n#include <chrono>\n#include <utility>\nint x = sizeof(std::chrono::seconds);\nint *make() { for (int i : {1, 2}) (void)i; return new int; }\nauto k = std::string::npos;\nint f(std::pair<int, int> *p) { return p->first; }\n' > "$D/keep.cc"

C='-*,misc-include-cleaner'
missing() { echo "warning: no header providing \"$1\" is directly included [misc-include-cleaner]"; }
unused() { echo "warning: included header $1 is not used directly [misc-include-cleaner]"; }
out=$("$BIN" --checks="$C" "$D/m.cc" -- -std=c++17 2>/dev/null | grep 'warning:' | sed 's/^.*m\.cc://') || true
assert_eq "include-cleaner: findings" "$out" "3:1: $(unused c.h)
5:1: $(unused empty.h)
6:1: $(unused vector)
7:1: $(unused algorithm)
12:1: $(unused map)
15:11: $(missing n::A)
16:12: $(missing n::fa)
16:34: $(missing AMAC)
16:42: $(missing n::e0)
16:51: $(missing n::va)
17:8: $(missing std::string)
17:23: $(missing std::size_t)
17:53: $(missing std::move)
17:62: $(missing ssize_t)
18:42: $(missing printf)"
# Headers not guarded from the top (<cstdio>) and uses that are not spelled.
out=$("$BIN" --checks="$C" "$D/keep.cc" -- -std=c++17 2>/dev/null) || true
assert_not_contains "include-cleaner: no unused header for implicit uses" "$out" "not used directly"
assert_not_contains "include-cleaner: members of std types" "$out" "std::string::npos"
out=$("$BIN" --config="{Checks: '$C', CheckOptions: {misc-include-cleaner.MissingIncludes: false, misc-include-cleaner.IgnoreHeaders: 'vector;map'}}" \
  "$D/m.cc" -- -std=c++17 2>/dev/null | grep 'warning:' | sed 's/^.*m\.cc://') || true
assert_eq "include-cleaner: options" "$out" "3:1: $(unused c.h)
5:1: $(unused empty.h)
7:1: $(unused algorithm)"

printf '#pragma once\n#define TYPED_TEST_CASE(a, b) static_assert(true, "")\n#define TYPED_TEST_SUITE(a, b) static_assert(true, "")\n#define REGISTER_TYPED_TEST_CASE_P(a, ...) static_assert(true, "")\n' > "$D/gtest/gtest-typed-test.h"
cat > "$D/gtest/gtest.h" <<'EOF'
#pragma once
#include "gtest/gtest-typed-test.h"
namespace testing {
class TestSuite {};
using TestCase = TestSuite;
class TestInfo { public: const char* test_case_name() const; const char* test_suite_name() const; };
class TestEventListener { public: virtual void OnTestCaseStart(const TestCase&); virtual void OnTestSuiteStart(const TestSuite&); };
class EmptyTestEventListener : public TestEventListener {};
class UnitTest { public: TestCase* current_test_case() const; int total_test_case_count() const; TestSuite* current_test_suite() const; int total_test_suite_count() const; };
class Test { public: static void SetUpTestCase(); static void TearDownTestCase(); static void SetUpTestSuite(); static void TearDownTestSuite(); };
}
EOF
cat > "$D/g.cc" <<'EOF'
#include "gtest/gtest.h"
TYPED_TEST_CASE(A, B);
REGISTER_TYPED_TEST_CASE_P(A, x);
class F : public ::testing::Test {
 public:
  static void SetUpTestCase();
};
void F::SetUpTestCase() { F::TearDownTestCase(); }
class G : public F { static void SetUpTestCase() { F::SetUpTestCase(); } };
using testing::TestCase;
TestCase *tc;
struct L : testing::EmptyTestEventListener {
  void OnTestCaseStart(const testing::TestCase &c) override {}
};
void f(testing::TestInfo *i, testing::UnitTest &u, L l) {
  u.current_test_case(); u.total_test_case_count(); l.OnTestCaseStart(*tc);
}
void h(testing::TestInfo *i) { i->test_case_name(); }
#ifdef TYPED_TEST_CASE
#endif
struct Other { static void SetUpTestCase(); void test_case_name(); };
void k(Other o) { o.test_case_name(); Other::SetUpTestCase(); }
EOF
case_msg="warning: Google Test APIs named with 'case' are deprecated; use equivalent APIs named with 'suite' [google-upgrade-googletest-case]"
out=$("$BIN" --checks='-*,google-upgrade-googletest-case' "$D/g.cc" -- -std=c++17 -I"$D" 2>/dev/null | grep 'g\.cc:' | sed 's/^.*g\.cc://; s/: warning:.*//' | tr '\n' ' ') || true
assert_eq "upgrade-googletest-case: positions" "$out" \
  "2:1 3:1 6:15 8:9 8:30 9:34 9:55 10:16 11:1 13:8 13:39 16:5 16:28 16:55 18:35 19:2 "
assert_contains "upgrade-googletest-case: message" \
  "$("$BIN" --checks='-*,google-upgrade-googletest-case' "$D/g.cc" -- -std=c++17 -I"$D" 2>/dev/null)" "$case_msg"

# Names in nested std namespaces belong to the namespace's header.
printf '#include <thread>\n#include <map>\nauto a = std::chrono::seconds(1);\nvoid f() { std::this_thread::yield(); }\nstd::map<int, int> m;\n' > "$D/ns.cc"
out=$("$BIN" --checks="$C" "$D/ns.cc" -- -std=c++17 2>/dev/null | grep 'warning:' | sed 's/^.*ns\.cc://') || true
assert_eq "include-cleaner: nested std namespaces" "$out" "3:23: $(missing std::chrono::seconds)"
