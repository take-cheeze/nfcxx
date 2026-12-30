# realcode: differences from clang-tidy 23 found on real code. Expected positions are clang-tidy's.
# $1 check, $2 fixture: the `line:col` of each finding, in order
realcode_at() {
  "$BIN" --semantic --checks="-*,$1" "$TMP/$2" -- -std=c++17 2>/dev/null |
    sed -n "s|^.*/$2:\([0-9]*:[0-9]*\): warning: .*\[$1\]$|\1|p" | sort -t: -k1n -k2n | tr '\n' ' '
}

cat > "$TMP/rc_macro.cpp" <<'EOF'
#define OPS(N) N<1>, N<2>
#define NEXT goto* kNext[(pc++)->op]
#define MEMBER(x) (x->y)
#define SUM(x) x + 1
#define CALL(x) f(x, x++)
#define CAST(x) (x*)
#define NAMED(x) int x = 0
#define SUB(x) a[x]
#define ONE f(1) + 2
#define TWO (1) + x + 1
#define PTR int *
#define LIST 1 + 2, 3
EOF
assert_eq "bugprone-macro-parentheses" "$(realcode_at bugprone-macro-parentheses rc_macro.cpp)" \
  "1:22 2:18 3:20 4:18 5:22 10:21 "

cat > "$TMP/rc_braces.cpp" <<'EOF'
template <int O> int f(int x) {
  if constexpr (O == 0) { return x; }
  else if constexpr (O == 1) return x + 1;
  else return x + 2;
}
template <int O> int g(int x) {
  if constexpr (O == 0) return x;
  else if constexpr (O == 1) return x + 1;
  else return x + 2;
}
EOF
assert_eq "readability-inconsistent-ifelse-braces of if constexpr" \
  "$(realcode_at readability-inconsistent-ifelse-braces rc_braces.cpp)" "3:29 4:7 "

cat > "$TMP/rc_static.cpp" <<'EOF'
#include <csignal>
#include <memory>
struct M { int x; M() {} };
struct Agg { int x = 1; };
struct P { int x; };
struct E {};
struct sigaction old_action;
std::shared_ptr<int> last;
static M m;
Agg agg;
P plain;
P braced{};
extern P elsewhere;
E empty;
std::unique_ptr<int> owned;
EOF
assert_eq "fuchsia-statically-constructed-objects" \
  "$(realcode_at fuchsia-statically-constructed-objects rc_static.cpp)" "7:1 8:1 9:1 11:1 15:1 "
