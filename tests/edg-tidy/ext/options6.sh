# CheckOptions against clang-tidy 23, both settings: the expected lines are its own.
mkdir -p "$TMP/options6"
options6_case() {
  local label="$1" check="$2" file="$3" options="$4" got want
  want="$(cat)"
  got="$("$BIN" --checks="-*,$check" --config="{CheckOptions: {$options}}" --semantic "$TMP/options6/$file" -- -std=c++20 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^[^:]*/$file:##;s/: warning: /: /;s/ \[[^ ]*\]$//" | LC_ALL=C sort)" || true
  assert_eq "options6 $label" "$got" "$(LC_ALL=C sort <<<"$want")"
}
cat > "$TMP/options6/oop57.cc" <<'XEOF'
extern "C" void *memset(void *, int, unsigned long);
struct P { int x; virtual ~P(); };
void wipe(void *, int, unsigned long);
void f(P &p) { memset(&p, 0, sizeof(P)); wipe(&p, 0, sizeof(P)); }
XEOF
options6_case "oop57 default" cert-oop57-cpp oop57.cc "cert-oop57-cpp.MemSetNames: ''" <<'XEOF'
4:16: calling 'memset' on a non-trivially default constructible class is undefined
XEOF
options6_case "oop57 wipe" cert-oop57-cpp oop57.cc "cert-oop57-cpp.MemSetNames: '::wipe'" <<'XEOF'
4:16: calling 'memset' on a non-trivially default constructible class is undefined
4:42: calling 'wipe' on a non-trivially default constructible class is undefined
XEOF
cat > "$TMP/options6/trail.cc" <<'XEOF'
int f(int a) { return a; }
void h() { auto l = [](int x) { return x; }; auto m = [](int x) -> int { return x; }; (void)l; (void)m; }
auto g() { return 1; }
XEOF
options6_case "trailing-functions true" modernize-use-trailing-return-type trail.cc "modernize-use-trailing-return-type.TransformFunctions: 'true'" <<'XEOF'
1:5: use a trailing return type for this function
2:21: use a trailing return type for this lambda
XEOF
options6_case "trailing-functions false" modernize-use-trailing-return-type trail.cc "modernize-use-trailing-return-type.TransformFunctions: 'false'" <<'XEOF'
2:21: use a trailing return type for this lambda
XEOF
options6_case "trailing-lambdas all" modernize-use-trailing-return-type trail.cc "modernize-use-trailing-return-type.TransformLambdas: 'all'" <<'XEOF'
1:5: use a trailing return type for this function
2:21: use a trailing return type for this lambda
XEOF
options6_case "trailing-lambdas all_except_auto" modernize-use-trailing-return-type trail.cc "modernize-use-trailing-return-type.TransformLambdas: 'all_except_auto'" <<'XEOF'
1:5: use a trailing return type for this function
2:21: use a trailing return type for this lambda
XEOF
options6_case "trailing-lambdas none" modernize-use-trailing-return-type trail.cc "modernize-use-trailing-return-type.TransformLambdas: 'none'" <<'XEOF'
1:5: use a trailing return type for this function
XEOF
cat > "$TMP/options6/trail2.cc" <<'XEOF'
void h(int y) { auto a = [](auto x) { return x; }; auto b = [](int x) { return x; }; auto c = [y]{ }; auto d = [](auto x) -> auto { return x; }; auto e = [](auto &x) -> decltype(auto) { return x; }; auto f = []() { return nullptr; }; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; a(1); b(1); }
XEOF
options6_case "trailing-auto all" modernize-use-trailing-return-type trail2.cc "modernize-use-trailing-return-type.TransformLambdas: 'all'" <<'XEOF'
1:209: use a trailing return type for this lambda
1:26: use a trailing return type for this lambda
1:61: use a trailing return type for this lambda
1:95: use a trailing return type for this lambda
XEOF
options6_case "trailing-auto all_except_auto" modernize-use-trailing-return-type trail2.cc "modernize-use-trailing-return-type.TransformLambdas: 'all_except_auto'" <<'XEOF'
1:209: use a trailing return type for this lambda
1:61: use a trailing return type for this lambda
1:95: use a trailing return type for this lambda
XEOF
cat > "$TMP/options6/trail3.cc" <<'XEOF'
void h(int y) { auto a = [](auto x) { return 1; }; auto b = [](auto x) { }; auto c = []<class T>(T x) { return x; }; auto d = [](auto... x) { return (x + ...); }; (void)a; (void)b; (void)c; (void)d; }
template <class T> void g(T t) { auto e = [](int x) { return x; }; auto f = [&] { return t; }; (void)e; (void)f; }
XEOF
options6_case "trailing-dependent all" modernize-use-trailing-return-type trail3.cc "modernize-use-trailing-return-type.TransformLambdas: 'all'" <<'XEOF'
1:127: use a trailing return type for this lambda
1:26: use a trailing return type for this lambda
1:61: use a trailing return type for this lambda
1:86: use a trailing return type for this lambda
2:43: use a trailing return type for this lambda
2:77: use a trailing return type for this lambda
XEOF
options6_case "trailing-dependent all_except_auto" modernize-use-trailing-return-type trail3.cc "modernize-use-trailing-return-type.TransformLambdas: 'all_except_auto'" <<'XEOF'

XEOF
cat > "$TMP/options6/redcast.cc" <<'XEOF'
using I = int;
int f(int a) { return static_cast<int>(a); }
long g(long b) { return static_cast<long>(b); }
int h(I a) { return static_cast<int>(a); }
I i(int a) { return static_cast<I>(a); }
int j(const int &a) { return static_cast<int>(a); }
int k(char c) { return (int)c; }
XEOF
options6_case "casting-aliases false" readability-redundant-casting redcast.cc "readability-redundant-casting.IgnoreTypeAliases: 'false'" <<'XEOF'
2:23: redundant explicit casting to the same type 'int' as the sub-expression, remove this casting
3:25: redundant explicit casting to the same type 'long' as the sub-expression, remove this casting
XEOF
options6_case "casting-aliases true" readability-redundant-casting redcast.cc "readability-redundant-casting.IgnoreTypeAliases: 'true'" <<'XEOF'
2:23: redundant explicit casting to the same type 'int' as the sub-expression, remove this casting
3:25: redundant explicit casting to the same type 'long' as the sub-expression, remove this casting
4:21: redundant explicit casting to the same type 'int' as the sub-expression, remove this casting
5:21: redundant explicit casting to the same type 'I' (aka 'int') as the sub-expression, remove this casting
XEOF
cat > "$TMP/options6/narrow3.cc" <<'XEOF'
void f(int i) {
  int b = 1.0;
  long l = 2.0;
  unsigned u = 4.0;
  b += 2.0;
  b = i + 1.0;
  int k = 1.5;
}
XEOF
options6_case "narrowing-pedantic false" bugprone-narrowing-conversions narrow3.cc "bugprone-narrowing-conversions.PedanticMode: 'false'" <<'XEOF'
6:7: narrowing conversion from 'double' to 'int'
7:11: narrowing conversion from constant 'double' to 'int'
XEOF
options6_case "narrowing-pedantic true" bugprone-narrowing-conversions narrow3.cc "bugprone-narrowing-conversions.PedanticMode: 'true'" <<'XEOF'
2:11: constant value should be of type of type 'int' instead of 'double'
3:12: constant value should be of type of type 'long' instead of 'double'
4:16: constant value should be of type of type 'unsigned int' instead of 'double'
5:8: constant value should be of type of type 'int' instead of 'double'
6:7: narrowing conversion from 'double' to 'int'
7:11: narrowing conversion from constant 'double' to 'int'
XEOF
cat > "$TMP/options6/special.cc" <<'XEOF'
struct NC { NC(const NC &) = delete; NC &operator=(const NC &) = delete; NC() = default; };
struct A { NC n; ~A() {} };
struct B { A(*p)(); ~B() {} };
struct C : NC { ~C() {} };
struct D { int &r; ~D() {} };
XEOF
options6_case "deleted-copy false" cppcoreguidelines-special-member-functions special.cc "cppcoreguidelines-special-member-functions.AllowImplicitlyDeletedCopyOrMove: 'false'" <<'XEOF'
1:8: class 'NC' defines a copy constructor and a copy assignment operator but does not define a destructor, a move constructor or a move assignment operator
2:8: class 'A' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
3:8: class 'B' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
4:8: class 'C' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
5:8: class 'D' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
XEOF
options6_case "deleted-copy true" cppcoreguidelines-special-member-functions special.cc "cppcoreguidelines-special-member-functions.AllowImplicitlyDeletedCopyOrMove: 'true'" <<'XEOF'
1:8: class 'NC' defines a copy constructor and a copy assignment operator but does not define a destructor, a move constructor or a move assignment operator
3:8: class 'B' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
5:8: class 'D' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
XEOF
cat > "$TMP/options6/special2.cc" <<'XEOF'
struct NCtor { NCtor(const NCtor &) = delete; NCtor &operator=(const NCtor &); NCtor(NCtor &&); NCtor &operator=(NCtor &&); ~NCtor(); };
struct NAsg { NAsg(const NAsg &); NAsg &operator=(const NAsg &) = delete; NAsg(NAsg &&); NAsg &operator=(NAsg &&); ~NAsg(); };
struct NC { NC(const NC &) = delete; NC &operator=(const NC &) = delete; NC(NC &&); NC &operator=(NC &&); ~NC(); };
struct NM { NM(const NM &); NM &operator=(const NM &); NM(NM &&) = delete; NM &operator=(NM &&) = delete; ~NM(); };
struct OneCtor { NCtor m; ~OneCtor() {} };
struct OneAsg { NAsg m; ~OneAsg() {} };
struct Both { NC m; ~Both() {} };
struct BothDef { NC m; BothDef(BothDef &&) = default; ~BothDef() {} };
struct MoveDel { NM m; ~MoveDel() {} };
struct MoveOnly { NC m; MoveOnly &operator=(MoveOnly &&) = default; };
struct CopyOnly { NC m; CopyOnly(const CopyOnly &) = delete; };
struct Ref { int &r; ~Ref() {} };
struct CRef { const int c; ~CRef() {} };
XEOF
options6_case "deleted-copy-move false" cppcoreguidelines-special-member-functions special2.cc "cppcoreguidelines-special-member-functions.AllowImplicitlyDeletedCopyOrMove: 'false'" <<'XEOF'
10:8: class 'MoveOnly' defines a move assignment operator but does not define a destructor, a copy constructor, a copy assignment operator or a move constructor
11:8: class 'CopyOnly' defines a copy constructor but does not define a destructor, a copy assignment operator, a move constructor or a move assignment operator
12:8: class 'Ref' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
13:8: class 'CRef' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
5:8: class 'OneCtor' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
6:8: class 'OneAsg' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
7:8: class 'Both' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
8:8: class 'BothDef' defines a non-default destructor and a move constructor but does not define a copy constructor, a copy assignment operator or a move assignment operator
9:8: class 'MoveDel' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
XEOF
options6_case "deleted-copy-move true" cppcoreguidelines-special-member-functions special2.cc "cppcoreguidelines-special-member-functions.AllowImplicitlyDeletedCopyOrMove: 'true'" <<'XEOF'
10:8: class 'MoveOnly' defines a move assignment operator but does not define a destructor or a move constructor
11:8: class 'CopyOnly' defines a copy constructor but does not define a destructor, a copy assignment operator, a move constructor or a move assignment operator
12:8: class 'Ref' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
13:8: class 'CRef' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
5:8: class 'OneCtor' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
6:8: class 'OneAsg' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
8:8: class 'BothDef' defines a non-default destructor and a move constructor but does not define a move assignment operator
9:8: class 'MoveDel' defines a non-default destructor but does not define a copy constructor, a copy assignment operator, a move constructor or a move assignment operator
XEOF
cat > "$TMP/options6/align.cc" <<'XEOF'
struct A { char a[200]; char b; };
struct B { int x; char y; };
XEOF
options6_case "struct-align 4" altera-struct-pack-align align.cc "altera-struct-pack-align.MaxConfiguredAlignment: '4'" <<'XEOF'
1:8: accessing fields in struct 'A' is inefficient due to poor alignment; currently aligned to 1 bytes, but recommended alignment is 4 bytes
2:8: accessing fields in struct 'B' is inefficient due to padding; only needs 5 bytes but is using 8 bytes
XEOF
options6_case "struct-align 256" altera-struct-pack-align align.cc "altera-struct-pack-align.MaxConfiguredAlignment: '256'" <<'XEOF'
1:8: accessing fields in struct 'A' is inefficient due to poor alignment; currently aligned to 1 bytes, but recommended alignment is 256 bytes
2:8: accessing fields in struct 'B' is inefficient due to poor alignment; currently aligned to 4 bytes, but recommended alignment is 8 bytes
XEOF
cat > "$TMP/options6/qualmix.cc" <<'XEOF'
void f(int *a, const int *b);
void f(int *a, const int *b) {}
void g(int a, const int b) {}
void h(const int &a, int b) {}
XEOF
options6_case "swap-qualifiers false" bugprone-easily-swappable-parameters qualmix.cc "bugprone-easily-swappable-parameters.QualifiersMix: 'false'" <<'XEOF'
4:8: 2 adjacent parameters of 'h' of similar type are easily swapped by mistake
XEOF
options6_case "swap-qualifiers true" bugprone-easily-swappable-parameters qualmix.cc "bugprone-easily-swappable-parameters.QualifiersMix: 'true'" <<'XEOF'
2:8: 2 adjacent parameters of 'f' of similar type are easily swapped by mistake
3:8: 2 adjacent parameters of 'g' of similar type are easily swapped by mistake
4:8: 2 adjacent parameters of 'h' of similar type are easily swapped by mistake
XEOF
cat > "$TMP/options6/qm2.cc" <<'XEOF'
void a(int x, const int y) {}
void b(int *x, const int *y) {}
void c(const int *x, volatile int *y) {}
void d(const int x, volatile int y) {}
void e(int &x, const int &y) {}
void f(int **x, const int **y) {}
void g(int *x, int *const y) {}
void h(long x, const int y) {}
void i(const int x, const int &y) {}
typedef const int CI; void j(CI x, int y) {}
void k(const char *s, char *t) {}
XEOF
options6_case "swap-qualifiers-more true" bugprone-easily-swappable-parameters qm2.cc "bugprone-easily-swappable-parameters.QualifiersMix: 'true'" <<'XEOF'
10:30: 2 adjacent parameters of 'j' of similar type are easily swapped by mistake
11:8: 2 adjacent parameters of 'k' of similar type are easily swapped by mistake
1:8: 2 adjacent parameters of 'a' of similar type are easily swapped by mistake
2:8: 2 adjacent parameters of 'b' of similar type are easily swapped by mistake
3:8: 2 adjacent parameters of 'c' of similar type are easily swapped by mistake
4:8: 2 adjacent parameters of 'd' of similar type are easily swapped by mistake
5:8: 2 adjacent parameters of 'e' of similar type are easily swapped by mistake
6:8: 2 adjacent parameters of 'f' of similar type are easily swapped by mistake
7:8: 2 adjacent parameters of 'g' of similar type are easily swapped by mistake
8:8: 2 adjacent parameters of 'h' of convertible types are easily swapped by mistake
9:8: 2 adjacent parameters of 'i' of similar type are easily swapped by mistake
XEOF
cat > "$TMP/options6/sctor.cc" <<'XEOF'
#include <string>
namespace my { template <class C> struct basic_string { basic_string(int, C); basic_string(const C *, int); }; }
void f() { std::string s('x', 5); my::basic_string<char> t('x', 5); std::string u("abc", 10); std::string_view v("abc", -1); }
XEOF
options6_case "string-names stdbasic_string+mybasic_string" bugprone-string-constructor sctor.cc "bugprone-string-constructor.StringNames: '::std::basic_string;::my::basic_string'" <<'XEOF'
3:24: string constructor parameters are probably swapped; expecting string(count, character)
3:58: string constructor parameters are probably swapped; expecting string(count, character)
3:81: length is bigger than string literal size
XEOF
cat > "$TMP/options6/dangle.cc" <<'XEOF'
#include <string>
#include <string_view>
namespace my { struct Ref { Ref(); Ref(const std::string &); }; }
void f() { my::Ref r; r = std::string(); std::string_view v; v = std::string(); }
my::Ref g() { std::string s; return s; }
std::string_view h() { std::string s; return s; }
XEOF
options6_case "handle-classes stdbasic_string_view" bugprone-dangling-handle dangle.cc "bugprone-dangling-handle.HandleClasses: 'std::basic_string_view'" <<'XEOF'
4:62: std::basic_string_view outlives its value
6:39: std::basic_string_view outlives its value
XEOF
options6_case "handle-classes myRef" bugprone-dangling-handle dangle.cc "bugprone-dangling-handle.HandleClasses: 'my::Ref'" <<'XEOF'
4:23: my::Ref outlives its value
5:30: my::Ref outlives its value
XEOF
cat > "$TMP/options6/retry.cc" <<'XEOF'
#define MY_RETRY(x) ({ long r; do { r = (x); } while (r == -1); r; })
#define TEMP_FAILURE_RETRY(x) MY_RETRY(x)
extern "C" int read(int, void *, int); 
int f() { return MY_RETRY(read(0,0,0) == 0) + TEMP_FAILURE_RETRY(read(0,0,0) == 0); }
XEOF
options6_case "retry-macros TEMP_FAILURE_RETRY" android-comparison-in-temp-failure-retry retry.cc "android-comparison-in-temp-failure-retry.RetryMacros: 'TEMP_FAILURE_RETRY'" <<'XEOF'
4:78: top-level comparison in TEMP_FAILURE_RETRY
XEOF
options6_case "retry-macros MY_RETRY" android-comparison-in-temp-failure-retry retry.cc "android-comparison-in-temp-failure-retry.RetryMacros: 'MY_RETRY'" <<'XEOF'
4:39: top-level comparison in MY_RETRY
4:78: top-level comparison in MY_RETRY
XEOF
cat > "$TMP/options6/apm.cc" <<'XEOF'
namespace {
struct S { void m() {} static void s() {} };
void fn() {}
}
XEOF
options6_case "anonymous-members true" llvm-prefer-static-over-anonymous-namespace apm.cc "llvm-prefer-static-over-anonymous-namespace.AllowMemberFunctionsInClass: 'true'" <<'XEOF'
3:6: function 'fn' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
XEOF
options6_case "anonymous-members false" llvm-prefer-static-over-anonymous-namespace apm.cc "llvm-prefer-static-over-anonymous-namespace.AllowMemberFunctionsInClass: 'false'" <<'XEOF'
2:17: place definition of method 'm' outside of an anonymous namespace
2:36: place definition of method 's' outside of an anonymous namespace
3:6: function 'fn' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
XEOF
cat > "$TMP/options6/apv.cc" <<'XEOF'
namespace {
int a = 1;
const int b = 2;
static int c = 3;
struct S { static int m; int f; };
int S::m = 0;
namespace n { extern int e; int d; }
void fn() { int local = 0; (void)local; }
}
XEOF
options6_case "anonymous-variables true" llvm-prefer-static-over-anonymous-namespace apv.cc "llvm-prefer-static-over-anonymous-namespace.AllowVariableDeclarations: 'true'" <<'XEOF'
8:6: function 'fn' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
XEOF
options6_case "anonymous-variables false" llvm-prefer-static-over-anonymous-namespace apv.cc "llvm-prefer-static-over-anonymous-namespace.AllowVariableDeclarations: 'false'" <<'XEOF'
2:5: variable 'a' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
3:11: variable 'b' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
4:12: place static variable 'c' outside of an anonymous namespace
6:8: variable 'm' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
7:33: variable 'd' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
8:6: function 'fn' is declared in an anonymous namespace; prefer using 'static' for restricting visibility
XEOF
cat > "$TMP/options6/deref.cc" <<'XEOF'
struct A { int a; int b; }; struct B { A x; }; struct W { int q; };
A f() { return A{1, 2}; } W g() { return W{1}; } B h() { return B{{1,2}}; } A k() { A a = {1, 2}; return a; }
XEOF
options6_case "designated-single true" modernize-use-designated-initializers deref.cc "modernize-use-designated-initializers.IgnoreSingleElementAggregates: 'true'" <<'XEOF'
2:17: use designated initializer list to initialize 'A'
2:67: use designated initializer list to initialize 'A'
2:91: use designated initializer list to initialize 'A'
XEOF
options6_case "designated-single false" modernize-use-designated-initializers deref.cc "modernize-use-designated-initializers.IgnoreSingleElementAggregates: 'false'" <<'XEOF'
2:17: use designated initializer list to initialize 'A'
2:43: use designated initializer list to initialize 'W'
2:66: use designated initializer list to initialize 'B'
2:67: use designated initializer list to initialize 'A'
2:91: use designated initializer list to initialize 'A'
XEOF
cat > "$TMP/options6/fsize3.cc" <<'XEOF'
struct S { int a, b, c; S() : a(1), b(2), c(3) { a = 4; } };
XEOF
options6_case "size-inits true" readability-function-size fsize3.cc "readability-function-size.CountMemberInitAsStmt: 'true', readability-function-size.StatementThreshold: '2'" <<'XEOF'
1:25: function 'S' exceeds recommended size/complexity thresholds
XEOF
options6_case "size-inits false" readability-function-size fsize3.cc "readability-function-size.CountMemberInitAsStmt: 'false', readability-function-size.StatementThreshold: '2'" <<'XEOF'

XEOF

# The fixes the options shape: what clang-tidy 23 writes.
options6_fix() {
  local label="$1" check="$2" options="$3" source="$4" want="$5"
  printf '%s\n' "$source" > "$TMP/options6/fix.cc"
  "$BIN" --checks="-*,$check" --config="{CheckOptions: {$options}}" --semantic --fix "$TMP/options6/fix.cc" -- -std=c++20 > /dev/null 2>&1 || true
  assert_eq "options6 $label" "$(grep -v '^$' "$TMP/options6/fix.cc")" "$want"
}
options6_const='void use(int); void f(int *p) { int a = 1; int *q = p; int &r = *p; use(a + *q + r); }'
options6_fix const-values-off misc-const-correctness "misc-const-correctness.TransformValues: 'false'" "$options6_const" \
  'void use(int); void f(int *p) { int a = 1; int  const*q = p; int  const&r = *p; use(a + *q + r); }'
options6_fix const-references-off misc-const-correctness "misc-const-correctness.TransformReferences: 'false'" "$options6_const" \
  'void use(int); void f(int *p) { int const a = 1; int  const*q = p; int &r = *p; use(a + *q + r); }'
options6_suffix='void f(unsigned u, float x) { bool a = u && x; }'
options6_fix suffix-lower readability-implicit-bool-conversion "" "$options6_suffix" \
  'void f(unsigned u, float x) { bool a = (u != 0u) && (x != 0.0f); }'
options6_fix suffix-upper readability-implicit-bool-conversion \
  "readability-implicit-bool-conversion.UseUpperCaseLiteralSuffix: 'true'" "$options6_suffix" \
  'void f(unsigned u, float x) { bool a = (u != 0U) && (x != 0.0F); }'
options6_fix math-header cppcoreguidelines-init-variables "cppcoreguidelines-init-variables.MathHeader: '<cmath>'" \
  'void f() { double d; }' '#include <cmath>
void f() { double d = NAN; }'

# Every name of a declaration is followed, not only the first.
printf '#include <string>\n#include <utility>\nvoid take(std::string);\nvoid f() {\n  std::string a, b;\n  take(std::move(b));\n  take(b);\n}\n' > "$TMP/options6/uam.cc"
options6_case "second declarator" bugprone-use-after-move uam.cc "" <<'XEOF'
7:8: 'b' used after it was moved
XEOF

# Told to look inside macros, a `typedef` in an argument is reported and kept.
options6_fix macro-typedef modernize-use-using "modernize-use-using.IgnoreMacros: 'false'" \
  '#define ID(x) x
ID(typedef int I;)' '#define ID(x) x
ID(typedef int I;)'

# A template's view has no constructor chosen yet: the pass must not crash.
cat > "$TMP/options6/tmplview.cc" <<'XEOF'
#include <string_view>
template <class T> void f(T x) { std::string_view v(x); (void)v; }
template <class T> void g(T x) { std::string_view w{x.data(), 1}; (void)w; }
void use(const char *p) { f(p); }
XEOF
out=$("$BIN" --semantic --checks='-*,bugprone-dangling-handle' "$TMP/options6/tmplview.cc" -- -std=c++17 2>&1 || true)
assert_eq "options6 dangling-handle template view" "$(grep -c crashed <<<"$out")" "0"
