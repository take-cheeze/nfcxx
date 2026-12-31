# --fix for checks the repository's own sources seldom trigger: the line each
# writes is the one clang-tidy 23 writes.
echo "=== fix-its of the rarer checks ==="

# fixed_line CHECK STD LINE...: apply CHECK's fixes to a file of those lines.
fixed_line() {
  local check="$1" std="$2"
  shift 2
  printf '%s\n' "$@" > "$TMP/rare_fix.cc"
  "$BIN" --semantic --fix --checks="-*,$check" "$TMP/rare_fix.cc" -- "-std=$std" >/dev/null 2>&1 || true
  cat "$TMP/rare_fix.cc"
}

out="$(fixed_line android-cloexec-accept c++17 '#include <sys/socket.h>' 'void f(int s) { accept(s, nullptr, nullptr); }')"
assert_contains "cloexec accept" "$out" 'accept4(s, nullptr, nullptr, SOCK_CLOEXEC)'
out="$(fixed_line android-cloexec-creat c++17 '#include <fcntl.h>' 'void f(const char *p) { creat(p, 0600); }')"
assert_contains "cloexec creat" "$out" 'open (p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)'
out="$(fixed_line android-cloexec-epoll-create1 c++17 '#include <sys/epoll.h>' 'void f() { epoll_create1(0); }')"
assert_contains "cloexec flag" "$out" 'epoll_create1(0 | EPOLL_CLOEXEC)'

out="$(fixed_line bugprone-inaccurate-erase c++17 '#include <algorithm>' '#include <vector>' \
  'void f(std::vector<int> &v) { v.erase(std::remove(v.begin(), v.end(), 1)); }')"
assert_contains "inaccurate erase" "$out" 'v.end(), 1), v.end()); }'
out="$(fixed_line bugprone-copy-constructor-init c++17 'struct B { B() = default; B(const B &) = default; int m; };' \
  'struct D : B { D(const D &o) {} };')"
assert_contains "base copy" "$out" 'D(const D &o)  : B(o) {} };'
out="$(fixed_line bugprone-swapped-arguments c++17 'void s(double, int);' 'void f(int i, double d) { s(i, d); }')"
assert_contains "swapped arguments" "$out" 's(d, i);'
out="$(fixed_line bugprone-unused-raii c++17 '#include <string>' 'void f() { std::string("x"); int y = 0; (void)y; }')"
assert_contains "unused raii" "$out" 'std::string give_me_a_name("x");'

out="$(fixed_line modernize-type-traits c++17 '#include <type_traits>' \
  'typename std::enable_if<true, int>::type x = 0; bool b = std::is_integral<int>::value;')"
assert_contains "type traits" "$out" 'std::enable_if_t<true, int> x = 0; bool b = std::is_integral_v<int>;'
out="$(fixed_line modernize-use-constraints c++20 '#include <type_traits>' \
  'template <class T> typename std::enable_if<std::is_integral_v<T>, T>::type c(T t) { return t; }')"
assert_contains "constraints" "$out" 'template <class T> T c(T t) requires (std::is_integral_v<T>) { return t; }'
out="$(fixed_line modernize-use-designated-initializers c++20 'struct P { int a; int b; };' 'P p{1, 2};')"
assert_contains "designators" "$out" 'P p{.a=1, .b=2};'
out="$(fixed_line modernize-macro-to-enum c++17 '#define ONE 1' '#define TWO 2 // two' '' 'int x = ONE + TWO;')"
assert_eq "macro to enum" "$(cat <<'EOF'
enum {
ONE = 1,
TWO = 2 // two
};

int x = ONE + TWO;
EOF
)" "$out"
out="$(fixed_line modernize-use-override c++17 'struct B { virtual void f(); virtual ~B(); };' \
  'struct D : B { virtual void f(); virtual ~D(); };')"
assert_contains "override drops virtual" "$out" 'struct D : B { void f() override; ~D() override; };'

out="$(fixed_line performance-inefficient-algorithm c++17 '#include <algorithm>' '#include <set>' \
  'void f(std::set<int> &s) { (void)std::find(s.begin(), s.end(), 1); }')"
assert_contains "container method" "$out" '(void)s.find(1);'
out="$(fixed_line performance-for-range-copy c++17 '#include <string>' '#include <vector>' \
  'void f(const std::vector<std::string> &v) { for (auto s : v) (void)s.size(); }')"
assert_contains "range copy" "$out" 'for (const auto &s : v)'

out="$(fixed_line readability-container-contains c++20 '#include <set>' \
  'bool f(std::set<int> &s) { return s.count(1) == 0 || s.count(2) > 0; }')"
assert_contains "contains" "$out" '!s.contains(1) || s.contains(2)'
out="$(fixed_line readability-delete-null-pointer c++17 'void f(int *p) { if (p) delete p; }')"
assert_contains "delete null" "$out" 'void f(int *p) { delete p; }'
out="$(fixed_line readability-non-const-parameter c++17 'int f(int *p);' 'int f(int *p) { return *p; }')"
assert_eq "pointer to const" "$(cat <<'EOF'
int f(const int *p);
int f(const int *p) { return *p; }
EOF
)" "$out"
out="$(fixed_line readability-redundant-member-init c++17 '#include <string>' \
  'struct S { std::string a, b; int k; S() : a(), b(), k(1) {} };')"
assert_contains "member inits" "$out" 'S() : k(1) {} };'
out="$(fixed_line readability-uniqueptr-delete-release c++17 '#include <memory>' \
  'void f(std::unique_ptr<int> &p) { delete p.release(); }')"
assert_contains "delete release" "$out" '{ p = nullptr; }'
out="$(fixed_line readability-enum-initial-value c++17 'enum E { a, b = 2, c = 3 };')"
assert_contains "enum values" "$out" 'enum E { a = 0, b = 2, c = 3 };'
out="$(fixed_line readability-string-compare c++17 '#include <string>' \
  'bool f(const std::string &a) { return a.compare("x") != 0; }')"
assert_contains "string compare" "$out" 'return a != "x"; }'
out="$(fixed_line cppcoreguidelines-misleading-capture-default-by-value c++17 \
  'struct M { int m; void f() { int l = 1; auto a = [=] { return m + l; }; (void)a; } };')"
assert_contains "capture names" "$out" '[this, l]'
