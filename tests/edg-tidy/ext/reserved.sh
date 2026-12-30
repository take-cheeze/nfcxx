# Token checks: reserved identifiers, void argument lists, type traits.
# The expected positions are clang-tidy 23's for the same fixtures.

cat > "$TMP/reserved.cc" <<'SRC'
extern "C" unsigned __x1(void);
extern "C" { void g(void); }
void h(void);
typedef struct { int x; } __b;
typedef __b c__d;
static inline __b __from(unsigned short b) { __b r; r.x = b; return r; }
int _Up; int _low; int a__b;
void k() { int __loc = 0; (void)__loc; __from(1); }
struct S { int __m; void __f(int __p); int _Q; };
namespace __ns { enum __E { __A }; }
template <class __T> struct __W {};
#define __MAC 1
using _Al = int;
SRC
reserved_positions() {
  "$BIN" --checks="-*,$1" "$TMP/$2" -- -std=c++17 | sed -n 's/^.*'"$2"':\([0-9]*:[0-9]*\): warning.*/\1/p' | tr '\n' ' '
}
assert_eq "reserved-identifier declarations" "$(reserved_positions bugprone-reserved-identifier reserved.cc)" \
  "1:21 4:27 5:13 6:19 7:5 7:14 7:24 8:16 9:16 9:26 9:34 9:44 10:11 10:23 10:29 11:17 11:29 12:9 13:7 "
assert_eq "redundant-void-arg leaves C linkage" "$(reserved_positions modernize-redundant-void-arg reserved.cc)" "3:8 "

cat > "$TMP/traits.cc" <<'SRC'
#include <type_traits>
static_assert(std::is_void<void>::value && !::std::is_void<int>::value);
SRC
assert_eq "type-traits reports at the qualified name" "$(reserved_positions modernize-type-traits traits.cc)" "2:15 2:45 "

# Declarators after an attribute or a specifier, and before an assembler label.
{
  cat >"$TMP/resv.cpp" <<'X'
extern const char t__a __asm__("_Za");
inline __attribute__((used)) void *__v_new(int n);
inline void *__v_two(int n);
class C { public: int *__m; };
X
  out=$("$BIN" --semantic --checks='-*,bugprone-reserved-identifier' "$TMP/resv.cpp" -- -std=c++17 2>&1 |
    grep -o '[0-9]*:[0-9]*: warning:' | sed 's/: warning://' | tr '\n' ' ')
  assert_eq "reserved names after attributes and specifiers" "$out" "1:19 2:36 3:14 4:24 "
}
