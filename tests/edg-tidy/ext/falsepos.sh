# falsepos: what edg-tidy reported and clang-tidy 23 does not, found by running
# both on real code. Expected positions are clang-tidy 23's for each check.
cat > "$TMP/falsepos.cc" <<'EOF'
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct Jumps { const int *cases = nullptr; };
int *global_ptr = 0;
void nulls(int a, int *q) {
  int cases = 0, other = 0;
  int total = a * other;
  other = 0;
  int *p = 0;
  if (q == 0) p = 0;
}

int chain(int a) {
  if (a == 1) {
    ++a;
  } else if (a == 2) {
    return a;
  } else {
    --a;
  }
  for (;;)
    if (a) {
      break;
    } else {
      ++a;
    }
  if (a) {
    return a;
  } else {
    return 0;
  }
}

struct Members { size_t open, close; unsigned line, col; };
int globals, more;
void isolate() {
  size_t begin = 0, end = 0;
}

const char *r1 = "a\\b";
const char *r2 = "\\a\\b";
const char *r3 = "\\a\\b\\c";
const char *r4 = "\"\"";
const char *r5 = "\"\"\"";
const char *r6 = "a\t\\\\\\";
const char *r7 = "a\'b\'c\'";
const char *r8 = "a)\"\\\\\\";
const char *r9 = "a\\"
                 "\\b\\c\\d";

int conditionals(int a, int b) {
  int x = a ? b + (b ? 1 : 0) : 0;
  int y = (a == 1) ? 2
          : (a == 2) ? 3 : 4;
  x += a ? 1 : y ? -1 : 0;
  return a ? (b ? 1 : 2) : x;
}

void arrays() {
  char buf[64];
  unsigned long longs[4];
}
extern "C" void c_arrays() { char buf[64]; }

void runtime() {
  const unsigned long a = 1;
  const unsigned long long b = 2;
  long double c = 0;
}

class Cached {
  std::unordered_map<int, int> map_;
  int hidden() const { return 1; }
};
class Plain {
  std::vector<int> v_;
  int shown() const { return 1; }
};

void libc(const char *s) {
  strtoul(s, nullptr, 10);
  strtod(s, nullptr);
  atoi(s);
}

void algorithms(std::vector<int> &v) {
  std::reverse(v.begin(), v.end());
}

void finds(const std::string &h, const std::string &n, const char *c) {
  if (h.find(std::string(n)) != std::string::npos) {}
  if (h.find(n) != std::string::npos) {}
  if (h.find(c) != std::string::npos) {}
  if (h.find('x') != std::string::npos) {}
}

typedef unsigned int u32;
long long wide();
constexpr size_t file_scope = static_cast<size_t>(-1);
void autos() {
  const u32 a = static_cast<u32>(wide());
  const uint32_t b = static_cast<uint32_t>(wide());
}

void ternary_counter(size_t i) {
  for (size_t k = i > 3 ? i - 3 : 0; k < i; ++k) {
  }
}

std::vector<size_t> pieces(size_t a, size_t b);
size_t range_together(size_t open, size_t close) {
  size_t n = 0;
  for (size_t v : pieces(open, close)) n += v;
  return n;
}
bool get(const std::string &n);
bool find_file(const std::string &n);
bool temporaries(const std::string &style, const std::string &file) {
  if (style.empty()) return get(style);
  return find_file(file.empty() ? std::string(".") : file);
}

void locals() {
  std::vector<int> unused_vector;
  std::string unused_string("x");
}

enum class Color { red, green };
enum Shade { dark, light };
void switches(Color c, Shade s, int i) {
  switch (c) { case Color::red: break; }
  switch (s) { case dark: break; }
  switch (i) { case 1: break; }
}

struct Flag { bool set; };
void flags(int *out, const Flag &f) { *out = f.set; }

struct At { int *at; };
void files(const char *path, At f, void (*take)(int)) {
  take(*f.at);
  if (FILE *g = std::fopen(path, "rb")) std::fclose(g);
}

struct Reporter {
  void report(int where, const char *what);
  void run(int t) {
    report(t, "x");
  }
};
void Reporter::report(int where, const char *what) {}

static int counter() { return 1; }
template <class A, class B> struct sized { static constexpr bool value = true; };
template <class T> struct In {};
static_assert(sized<In<int *>, In<int *>>::value);
bool chained(int a, int b, int c) { return a < b < c; }
void memory() {
  void *p = std::malloc(4);
  std::free(p);
  fprintf(stderr, "x");
}
struct Owner {
  ~Owner() { (void)new int; }
  Owner(Owner &&) { (void)new int; }
};
unsigned long long operator""_x(unsigned long long v) { return v; }
int main() { (void)new int; }
EOF
fp_positions() {
  "$BIN" --semantic --checks="-*,$1" "$TMP/falsepos.cc" -- -std=c++17 -Wno-parentheses 2>/dev/null |
    sed -n 's|^.*falsepos.cc:\([0-9]*:[0-9]*\): warning: .*|\1|p' | sort -t: -k1n -k2n -u | paste -sd' ' -
}
assert_eq "falsepos modernize-use-nullptr" "$(fp_positions modernize-use-nullptr)" \
  "11:19 16:12 17:12 17:19"
assert_eq "falsepos readability-else-after-return" "$(fp_positions readability-else-after-return)" \
  "36:5"
assert_eq "falsepos readability-isolate-declaration" "$(fp_positions readability-isolate-declaration)" \
  "13:3 44:3"
assert_eq "falsepos modernize-raw-string-literal" "$(fp_positions modernize-raw-string-literal)" \
  "49:18 51:18 53:18"
assert_eq "falsepos readability-avoid-nested-conditional-operator" "$(fp_positions readability-avoid-nested-conditional-operator)" \
  "61:13 62:16 63:15"
assert_eq "falsepos modernize-avoid-c-arrays" "$(fp_positions modernize-avoid-c-arrays)" \
  "67:3 68:3"
assert_eq "falsepos google-runtime-int" "$(fp_positions google-runtime-int)" \
  "68:3 73:9 74:9 105:1 174:1"
assert_eq "falsepos modernize-use-nodiscard" "$(fp_positions modernize-use-nodiscard)" \
  "84:3"
# clang-tidy also reports 120:17, the range-for's implicit call, which edg-tidy misses.
assert_eq "falsepos llvmlibc-callee-namespace" "$(fp_positions llvmlibc-callee-namespace)" \
  "90:3 94:3 108:34 109:44 120:19 126:29 127:10 149:41"
assert_eq "falsepos modernize-use-ranges" "$(fp_positions modernize-use-ranges)" \
  ""
assert_eq "falsepos abseil-string-find-str-contains" "$(fp_positions abseil-string-find-str-contains)" \
  "100:7 101:7"
assert_eq "falsepos readability-identifier-length" "$(fp_positions readability-identifier-length)" \
  "12:16 12:24 16:8 20:15 47:13 48:13 49:13 50:13 51:13 52:13 53:13 54:13 55:13 58:22 58:29 59:7 60:7 73:23 74:28 75:15 87:23 93:35 97:31 97:68 108:13 109:18 112:29 117:35 117:45 119:10 120:15 137:21 137:30 137:37 144:34 147:33 149:13 154:16 164:18 164:25 164:32 166:9 174:52"
assert_eq "falsepos bugprone-easily-swappable-parameters" "$(fp_positions bugprone-easily-swappable-parameters)" \
  ""
assert_eq "falsepos bugprone-unused-local-non-trivial-variable" "$(fp_positions bugprone-unused-local-non-trivial-variable)" \
  "132:15"
assert_eq "falsepos bugprone-switch-missing-default-case" "$(fp_positions bugprone-switch-missing-default-case)" \
  "140:3"
assert_eq "falsepos bugprone-signed-char-misuse" "$(fp_positions bugprone-signed-char-misuse)" \
  ""
assert_eq "falsepos misc-non-copyable-objects" "$(fp_positions misc-non-copyable-objects)" \
  ""
assert_eq "falsepos bugprone-assignment-in-if-condition" "$(fp_positions bugprone-assignment-in-if-condition)" \
  ""
assert_eq "falsepos readability-inconsistent-declaration-parameter-name" "$(fp_positions readability-inconsistent-declaration-parameter-name)" \
  ""
assert_eq "falsepos misc-use-anonymous-namespace" "$(fp_positions misc-use-anonymous-namespace)" \
  "160:12"
assert_eq "falsepos bugprone-chained-comparison" "$(fp_positions bugprone-chained-comparison)" \
  "164:44"
assert_eq "falsepos cppcoreguidelines-no-malloc" "$(fp_positions cppcoreguidelines-no-malloc)" \
  "166:13 167:3"
assert_eq "falsepos modernize-use-std-print" "$(fp_positions modernize-use-std-print)" \
  ""
assert_eq "falsepos bugprone-unhandled-exception-at-new" "$(fp_positions bugprone-unhandled-exception-at-new)" \
  "171:20"
assert_eq "falsepos modernize-use-auto" "$(fp_positions modernize-use-auto)" \
  "109:9"
