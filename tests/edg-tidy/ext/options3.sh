# CheckOptions against clang-tidy 23: the expected lines are its own.
mkdir -p "$TMP/options3"
options3_case() {
  local label="$1" checks="$2" file="$3" flags="$4" config="$5" got want
  want="$(cat)"
  # shellcheck disable=SC2086
  got="$("$BIN" --checks="-*,$checks" --config="$config" "$TMP/options3/$file" -- $flags 2>/dev/null |
    grep -E ': (warning|error): ' | sed "s#^[^:]*/$file:##;s#/[^ ']*/$file#$file#g;s/: warning: /: /" | LC_ALL=C sort)" || true
  assert_eq "options3 $label" "$got" "$want"
}
cat > "$TMP/options3/boollit.cpp" <<'XEOF'


#define T1 static_cast<bool>(1)
#define ID(x) x
#define TRUEV 1
bool a = T1;
bool b = ID(1);
bool c = TRUEV;
bool d = 1;
XEOF
options3_case "boollit.cpp 0" modernize-use-bool-literals boollit.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
9:10: converting integer literal to bool, use bool literal instead [modernize-use-bool-literals]
XEOF
cat > "$TMP/options3/chained.cpp" <<'XEOF'



#define CMP(a,b,c) (a < b < c)
#define ID(x) x
int f(int a, int b, int c) {
  int r = 0;
  r += CMP(a, b, c);
  r += ID(a < b < c);
  r += a < b < c;
  return r;
}
XEOF
options3_case "chained.cpp 0" bugprone-chained-comparison chained.cpp "-std=c++17 -Wno-parentheses" '{CheckOptions: {}}' <<'XEOF'
10:8: chained comparison 'v0 < v1 < v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions [bugprone-chained-comparison]
8:12: chained comparison 'v0 < v1 < v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions [bugprone-chained-comparison]
9:11: chained comparison 'v0 < v1 < v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions [bugprone-chained-comparison]
XEOF
options3_case "chained.cpp 1" bugprone-chained-comparison chained.cpp "-std=c++17 -Wno-parentheses" '{CheckOptions: {bugprone-chained-comparison.IgnoreMacros: '"'"'true'"'"'}}' <<'XEOF'
10:8: chained comparison 'v0 < v1 < v2' may generate unintended results, use parentheses to specify order of evaluation or a logical operator to separate comparison expressions [bugprone-chained-comparison]
XEOF
cat > "$TMP/options3/constparams.cpp" <<'XEOF'


#define DECL(n) void n(const int x)
#define CI const int
#define ID(x) x
DECL(f);
void g(CI y);
ID(void h(const int z);)
void i(const int w);
XEOF
options3_case "constparams.cpp 0" readability-avoid-const-params-in-decls constparams.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
9:8: parameter 'w' is const-qualified in the function declaration; const-qualification of parameters only has an effect in function definitions [readability-avoid-const-params-in-decls]
XEOF
cat > "$TMP/options3/constret.cpp" <<'XEOF'


#define CT const int
#define DEF(n) const int n()
#define ID(x) x
CT a();
DEF(b);
ID(const int c();)
const int d();
XEOF
options3_case "constret.cpp 0" readability-const-return-type constret.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
XEOF
options3_case "constret.cpp 1" readability-const-return-type constret.cpp "-std=c++17" '{CheckOptions: {readability-const-return-type.IgnoreMacros: '"'"'false'"'"'}}' <<'XEOF'
XEOF
cat > "$TMP/options3/designated.cpp" <<'XEOF'






struct S { int a; int b; };
struct One { int a; };
struct NonPod { int a; int b; ~NonPod(); };
#define MK S{1, 2}
#define ID(...) __VA_ARGS__
S a = MK;
S b = ID(S{3, 4});
S c = {5, 6};
One d = {1};
NonPod e{1, 2};
XEOF
options3_case "designated.cpp 3" modernize-use-designated-initializers designated.cpp "-std=c++20" '{CheckOptions: {modernize-use-designated-initializers.RestrictToPODTypes: '"'"'true'"'"'}}' <<'XEOF'
14:7: use designated initializer list to initialize 'S' [modernize-use-designated-initializers]
XEOF
cat > "$TMP/options3/enumclass.cpp" <<'XEOF'



#define DEF_ENUM(n) enum n { n##a }
#define ID(x) x
DEF_ENUM(E1);
ID(enum E2 { e2 };)
enum E3 { e3 };
struct S { enum In { in1 }; DEF_ENUM(E4); };
XEOF
options3_case "enumclass.cpp 1" cppcoreguidelines-use-enum-class enumclass.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-use-enum-class.IgnoreMacros: '"'"'true'"'"'}}' <<'XEOF'
8:6: enum 'E3' is unscoped, use 'enum class' instead [cppcoreguidelines-use-enum-class]
9:17: enum 'In' is unscoped, use 'enum class' instead [cppcoreguidelines-use-enum-class]
XEOF
cat > "$TMP/options3/equalsdefault.cpp" <<'XEOF'


#define CTOR(n) n() {}
#define BODY {}
#define ID(x) x
struct A { CTOR(A) };
struct B { B() BODY };
struct C { ID(C() {}) };
struct D { D() {} ~D() {} };
XEOF
cat > "$TMP/options3/equalsdelete.cpp" <<'XEOF'


#define DISALLOW(n) n(const n&); void operator=(const n&)
#define ID(x) x
class A { DISALLOW(A); public: int x; };
class B { ID(B(const B&);) public: int x; };
class C { C(const C&); public: int x; };
XEOF
options3_case "equalsdelete.cpp 0" modernize-use-equals-delete equalsdelete.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
7:11: use '= delete' to prohibit calling of a special member function [modernize-use-equals-delete]
XEOF
cat > "$TMP/options3/funcsize.cpp" <<'XEOF'




#define THREE(x) x++; x++; x++
#define DECLS int u; int v; int w
#define IFS if (a) { a++; } if (a) { a++; }
#define ID(x) x
void f(int a) {
  THREE(a);
  DECLS;
  IFS
  ID(a++; a++;)
  a++;
}
XEOF
options3_case "funcsize.cpp 0" readability-function-size funcsize.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
XEOF
options3_case "funcsize.cpp 1" readability-function-size funcsize.cpp "-std=c++17" '{CheckOptions: {readability-function-size.StatementThreshold: '"'"'3'"'"'}}' <<'XEOF'
9:6: function 'f' exceeds recommended size/complexity thresholds [readability-function-size]
XEOF
options3_case "funcsize.cpp 2" readability-function-size funcsize.cpp "-std=c++17" '{CheckOptions: {readability-function-size.IgnoreMacros: '"'"'true'"'"'}}' <<'XEOF'
XEOF
cat > "$TMP/options3/globals.cpp" <<'XEOF'



#define DEF(n) int n = 0
#define DECL int fromBody = 1;
#define ID(x) x
DEF(a1);
DECL
ID(int inArg = 0;)
int plain = 0;
int* ptr = nullptr;
static int internal = 0;
namespace { int anon = 0; int& anonref = anon; }
extern int ext;
const int k = 1;
XEOF
cat > "$TMP/options3/inconsistent.cpp" <<'XEOF'


#define DECL(n) void n(int aaa)
#define ID(x) x
DECL(f);
void f(int bbb) {}
ID(void g(int aaa);)
void g(int ccc) {}
void h(int aaa);
void h(int ddd) {}
XEOF
options3_case "inconsistent.cpp 0" readability-inconsistent-declaration-parameter-name inconsistent.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
9:6: function 'h' has a definition with different parameter names [readability-inconsistent-declaration-parameter-name]
XEOF
cat > "$TMP/options3/lambdaname.cpp" <<'XEOF'


#define NAME __func__
#define LOG() ((void)__func__)
#define ID(x) x
void f() {
  auto l = [] { (void)NAME; LOG(); ID((void)__func__); (void)__func__; };
  l();
}
XEOF
options3_case "lambdaname.cpp 0" bugprone-lambda-function-name lambdaname.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
7:23: inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly [bugprone-lambda-function-name]
7:29: inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly [bugprone-lambda-function-name]
7:45: inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly [bugprone-lambda-function-name]
7:62: inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly [bugprone-lambda-function-name]
XEOF
options3_case "lambdaname.cpp 1" bugprone-lambda-function-name lambdaname.cpp "-std=c++17" '{CheckOptions: {bugprone-lambda-function-name.IgnoreMacros: '"'"'true'"'"'}}' <<'XEOF'
7:62: inside a lambda, '__func__' expands to the name of the function call operator; consider capturing the name of the enclosing function explicitly [bugprone-lambda-function-name]
XEOF
cat > "$TMP/options3/makeshared.cpp" <<'XEOF'









namespace std {
template <class T> struct shared_ptr { shared_ptr(); explicit shared_ptr(T*); void reset(T*); void reset(); };
template <class T> struct unique_ptr { unique_ptr(); explicit unique_ptr(T*); void reset(T*); void reset(); };
}
#define NEWS std::shared_ptr<int>(new int(1))
#define ID(...) __VA_ARGS__
void f() {
  std::shared_ptr<int> a = NEWS;
  auto b = ID(std::unique_ptr<int>(new int(2)));
  auto c = std::shared_ptr<int>(new int(3));
  std::unique_ptr<int> d(new int);
  std::shared_ptr<int> e;
  e.reset(new int);
}
XEOF
cat > "$TMP/options3/memberinit.cpp" <<'XEOF'



#define INIT() a(0)
#define VAL 5
#define ID(x) x
struct S {
  S() : INIT(), b(VAL), c(ID(2)), d(3), e(), f{1.5}, g(true) {}
  int a; int b; int c; int d; int e; double f; bool g;
};
XEOF
options3_case "memberinit.cpp 0" modernize-use-default-member-init memberinit.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
9:14: use default member initializer for 'b' [modernize-use-default-member-init]
9:21: use default member initializer for 'c' [modernize-use-default-member-init]
9:28: use default member initializer for 'd' [modernize-use-default-member-init]
9:35: use default member initializer for 'e' [modernize-use-default-member-init]
9:45: use default member initializer for 'f' [modernize-use-default-member-init]
9:53: use default member initializer for 'g' [modernize-use-default-member-init]
9:7: use default member initializer for 'a' [modernize-use-default-member-init]
XEOF
options3_case "memberinit.cpp 1" modernize-use-default-member-init memberinit.cpp "-std=c++17" '{CheckOptions: {modernize-use-default-member-init.IgnoreMacros: '"'"'false'"'"'}}' <<'XEOF'
9:14: use default member initializer for 'b' [modernize-use-default-member-init]
9:21: use default member initializer for 'c' [modernize-use-default-member-init]
9:28: use default member initializer for 'd' [modernize-use-default-member-init]
9:35: use default member initializer for 'e' [modernize-use-default-member-init]
9:45: use default member initializer for 'f' [modernize-use-default-member-init]
9:53: use default member initializer for 'g' [modernize-use-default-member-init]
9:7: use default member initializer for 'a' [modernize-use-default-member-init]
XEOF
options3_case "memberinit.cpp 2" modernize-use-default-member-init memberinit.cpp "-std=c++17" '{CheckOptions: {modernize-use-default-member-init.UseAssignment: '"'"'true'"'"'}}' <<'XEOF'
9:14: use default member initializer for 'b' [modernize-use-default-member-init]
9:21: use default member initializer for 'c' [modernize-use-default-member-init]
9:28: use default member initializer for 'd' [modernize-use-default-member-init]
9:35: use default member initializer for 'e' [modernize-use-default-member-init]
9:45: use default member initializer for 'f' [modernize-use-default-member-init]
9:53: use default member initializer for 'g' [modernize-use-default-member-init]
9:7: use default member initializer for 'a' [modernize-use-default-member-init]
XEOF
cat > "$TMP/options3/passbyvalue.cpp" <<'XEOF'



namespace std { template <class T> struct remove_reference { typedef T type; };
template <class T> typename remove_reference<T>::type&& move(T&&); }
struct Big { Big(); Big(const Big&); Big(Big&&); };
#define CTOR(n) n(const Big& b) : m(b) {}
#define ID(x) x
struct A { CTOR(A) Big m; };
struct B { ID(B(const Big& b) : m(b) {}) Big m; };
struct C { C(const Big& b) : m(b) {} C(Big c, int) : m(c) {} Big m; };
XEOF
options3_case "passbyvalue.cpp 0" modernize-pass-by-value passbyvalue.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:17: pass by value and use std::move [modernize-pass-by-value]
11:14: pass by value and use std::move [modernize-pass-by-value]
11:40: pass by value and use std::move [modernize-pass-by-value]
9:12: pass by value and use std::move [modernize-pass-by-value]
XEOF
options3_case "passbyvalue.cpp 1" modernize-pass-by-value passbyvalue.cpp "-std=c++17" '{CheckOptions: {modernize-pass-by-value.IgnoreMacros: '"'"'true'"'"'}}' <<'XEOF'
11:14: pass by value and use std::move [modernize-pass-by-value]
11:40: pass by value and use std::move [modernize-pass-by-value]
XEOF
cat > "$TMP/options3/redcast.cpp" <<'XEOF'




#define CAST(x) static_cast<int>(x)
#define ID(x) x
typedef int I;
void f(int a, I b, short s) {
  int r = CAST(a);
  r = ID(static_cast<int>(a));
  r = static_cast<int>(a);
  r = static_cast<int>(b);
  r = static_cast<I>(a);
  r = static_cast<int>(s + s);
  long l = static_cast<long>(a) + 1L;
}
XEOF
options3_case "redcast.cpp 0" readability-redundant-casting redcast.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:7: redundant explicit casting to the same type 'int' as the sub-expression, remove this casting [readability-redundant-casting]
XEOF
options3_case "redcast.cpp 3" readability-redundant-casting redcast.cpp "-std=c++17" '{CheckOptions: {readability-redundant-casting.IgnoreImplicitCasts: '"'"'true'"'"'}}' <<'XEOF'
11:7: redundant explicit casting to the same type 'int' as the sub-expression, remove this casting [readability-redundant-casting]
XEOF
cat > "$TMP/options3/reddecl.cpp" <<'XEOF'


#define DECL(n) void n()
#define ID(x) x
void a(); DECL(a);
void b(); ID(void b();)
void c(); void c();
XEOF
cat > "$TMP/options3/redinit.cpp" <<'XEOF'



struct M { M(); };
struct Base { Base(); };
#define INIT m()
#define CTOR(n) n() : m() {}
#define ID(x) x
struct A { A() : INIT {} M m; };
struct B { CTOR(B) M m; };
struct C { C() : ID(m()) {} M m; };
struct D : Base { D() : Base(), m() {} D(const D&) : Base() {} M m; };
XEOF
cat > "$TMP/options3/simplifybool.cpp" <<'XEOF'


#define FALSE false
#define ISF(x) (x == false)
#define ID(x) x
bool f(bool a) {
  bool r = a == FALSE;
  r = ISF(a);
  r = ID(a == false);
  r = a == false;
  return r;
}
XEOF
cat > "$TMP/options3/smartget.cpp" <<'XEOF'


namespace std { template <class T> struct unique_ptr { T* get() const; T& operator*() const; T* operator->() const; explicit operator bool() const; }; }
struct S { int x; };
#define GET(p) p.get()->x
#define ID(x) x
void f(std::unique_ptr<S> p) {
  GET(p) = 1;
  ID(p.get()->x = 2;)
  p.get()->x = 3;
}
XEOF
options3_case "smartget.cpp 0" readability-redundant-smartptr-get smartget.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:3: redundant get() call on smart pointer [readability-redundant-smartptr-get]
XEOF
cat > "$TMP/options3/trivialswitch.cpp" <<'XEOF'


#define SW(x) switch (x) { default: break; }
#define ID(x) x
void f(int a) {
  SW(a)
  ID(switch (a) { case 1: break; })
  switch (a) { case 1: break; }
}
XEOF
cat > "$TMP/options3/typetraits.cpp" <<'XEOF'


namespace std { template <class T> struct is_integral { static const bool value = false; };
template <class T> struct remove_const { typedef T type; }; }
#define VAL(T) std::is_integral<T>::value
#define ID(x) x
bool a = VAL(int);
bool b = ID(std::is_integral<int>::value);
bool c = std::is_integral<int>::value;
typedef ID(std::remove_const<int>::type) D;
XEOF
options3_case "typetraits.cpp 1" modernize-type-traits typetraits.cpp "-std=c++17" '{CheckOptions: {modernize-type-traits.IgnoreMacros: '"'"'true'"'"'}}' <<'XEOF'
9:10: use c++17 style variable templates [modernize-type-traits]
XEOF
cat > "$TMP/options3/uppersuffix.cpp" <<'XEOF'


#define V 1u
#define ID(x) x
void f() {
  auto a = V;
  auto b = ID(2ul);
  auto c = 3l;
}
XEOF
options3_case "uppersuffix.cpp 0" readability-uppercase-literal-suffix uppersuffix.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
7:15: integer literal has suffix 'ul', which is not uppercase [readability-uppercase-literal-suffix]
8:12: integer literal has suffix 'l', which is not uppercase [readability-uppercase-literal-suffix]
XEOF
cat > "$TMP/options3/useusing.cpp" <<'XEOF'


#define TD typedef int T1;
#define TD2(n) typedef long n
#define ID(x) x
TD
TD2(T2);
ID(typedef char T3;)
typedef int T4;
#define TYPE int
typedef TYPE T5;
XEOF
options3_case "useusing.cpp 0" modernize-use-using useusing.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:1: use 'using' instead of 'typedef' [modernize-use-using]
9:1: use 'using' instead of 'typedef' [modernize-use-using]
XEOF
cat > "$TMP/options3/voidreturn.cpp" <<'XEOF'



void g();
#define RET return g()
#define ID(x) x
void a(int x) { if (x) { RET; } }
void b(int x) { if (x) { ID(return g();) } }
void c(int x) { if (x) { return g(); } }
void d(int x) { if (x) return g(); }
template <class T> void t(T x) { return x; }
XEOF
cat > "$TMP/options3/unsafe.c" <<'XEOF'






typedef __SIZE_TYPE__ size_t;
char *gets(char *);
char *strcpy(char *, const char *);
int sprintf(char *, const char *, ...);
void rewind(void *);
void setbuf(void *, char *);
int bcmp(const void *, const void *, size_t);
char *asctime(const void *);
int vfork(void);
void myfn(void);
void other(void);
void f(char *a, void *s) {
  gets(a);
  strcpy(a, a);
  sprintf(a, "x");
  rewind(s);
  setbuf(s, a);
  bcmp(a, a, 1);
  asctime(s);
  vfork();
  myfn();
  other();
  void (*p)(char*) = gets;
}
XEOF
options3_case "unsafe.c 0" bugprone-unsafe-functions unsafe.c "-std=c11" '{CheckOptions: {}}' <<'XEOF'
19:3: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
22:3: function 'rewind' has no error detection; 'fseek' should be used instead [bugprone-unsafe-functions]
23:3: function 'setbuf' has no error detection; 'setvbuf' should be used instead [bugprone-unsafe-functions]
24:3: function 'bcmp' is deprecated; 'memcmp' should be used instead [bugprone-unsafe-functions]
25:3: function 'asctime' is not bounds-checking and non-reentrant; 'strftime' should be used instead [bugprone-unsafe-functions]
26:3: function 'vfork' is insecure as it can lead to denial of service situations in the parent process; 'posix_spawn' should be used instead [bugprone-unsafe-functions]
29:22: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
XEOF
options3_case "unsafe.c 1" bugprone-unsafe-functions unsafe.c "-std=c11" '{CheckOptions: {bugprone-unsafe-functions.ReportDefaultFunctions: '"'"'false'"'"'}}' <<'XEOF'
XEOF
options3_case "unsafe.c 2" bugprone-unsafe-functions unsafe.c "-std=c11" '{CheckOptions: {bugprone-unsafe-functions.ReportMoreUnsafeFunctions: '"'"'false'"'"'}}' <<'XEOF'
19:3: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
22:3: function 'rewind' has no error detection; 'fseek' should be used instead [bugprone-unsafe-functions]
23:3: function 'setbuf' has no error detection; 'setvbuf' should be used instead [bugprone-unsafe-functions]
25:3: function 'asctime' is not bounds-checking and non-reentrant; 'strftime' should be used instead [bugprone-unsafe-functions]
29:22: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
XEOF
options3_case "unsafe.c 3" bugprone-unsafe-functions unsafe.c "-std=c11" '{CheckOptions: {bugprone-unsafe-functions.CustomFunctions: '"'"'::myfn,safer,is bad;^ns::,nsafe;gets,my_gets'"'"'}}' <<'XEOF'
19:3: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
19:3: function 'gets' is marked as unsafe; 'my_gets' should be used instead [bugprone-unsafe-functions]
22:3: function 'rewind' has no error detection; 'fseek' should be used instead [bugprone-unsafe-functions]
23:3: function 'setbuf' has no error detection; 'setvbuf' should be used instead [bugprone-unsafe-functions]
24:3: function 'bcmp' is deprecated; 'memcmp' should be used instead [bugprone-unsafe-functions]
25:3: function 'asctime' is not bounds-checking and non-reentrant; 'strftime' should be used instead [bugprone-unsafe-functions]
26:3: function 'vfork' is insecure as it can lead to denial of service situations in the parent process; 'posix_spawn' should be used instead [bugprone-unsafe-functions]
27:3: function 'myfn' is bad; 'safer' should be used instead [bugprone-unsafe-functions]
29:22: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
29:22: function 'gets' is marked as unsafe; 'my_gets' should be used instead [bugprone-unsafe-functions]
XEOF
options3_case "unsafe.c 4" bugprone-unsafe-functions unsafe.c "-std=c11" '{CheckOptions: {bugprone-unsafe-functions.CustomFunctions: '"'"'myfn;other'"'"'}}' <<'XEOF'
19:3: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
22:3: function 'rewind' has no error detection; 'fseek' should be used instead [bugprone-unsafe-functions]
23:3: function 'setbuf' has no error detection; 'setvbuf' should be used instead [bugprone-unsafe-functions]
24:3: function 'bcmp' is deprecated; 'memcmp' should be used instead [bugprone-unsafe-functions]
25:3: function 'asctime' is not bounds-checking and non-reentrant; 'strftime' should be used instead [bugprone-unsafe-functions]
26:3: function 'vfork' is insecure as it can lead to denial of service situations in the parent process; 'posix_spawn' should be used instead [bugprone-unsafe-functions]
27:3: function 'myfn' is marked as unsafe; it should not be used [bugprone-unsafe-functions]
28:3: function 'other' is marked as unsafe; it should not be used [bugprone-unsafe-functions]
29:22: function 'gets' is insecure, was deprecated and removed in C11 and C++14; 'fgets' should be used instead [bugprone-unsafe-functions]
XEOF
cat > "$TMP/options3/allowed.cpp" <<'XEOF'


#include <string>
struct O { std::string s; };
std::string d(const std::string s) { return s; }
O e(const O o) { return o; }
XEOF
options3_case "allowed.cpp 0" performance-no-automatic-move allowed.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
5:45: constness of 's' prevents automatic move [performance-no-automatic-move]
6:25: constness of 'o' prevents automatic move [performance-no-automatic-move]
XEOF
options3_case "allowed.cpp 1" performance-no-automatic-move allowed.cpp "-std=c++17" '{CheckOptions: {performance-no-automatic-move.AllowedTypes: '"'"'^O$'"'"'}}' <<'XEOF'
5:45: constness of 's' prevents automatic move [performance-no-automatic-move]
XEOF
cat > "$TMP/options3/charout.cpp" <<'XEOF'



namespace std { template <class C> struct basic_ostream { basic_ostream& operator<<(int); }; template <class C> basic_ostream<C>& operator<<(basic_ostream<C>&, C); template <class C> basic_ostream<C>& operator<<(basic_ostream<C>&, unsigned char); template <class C> basic_ostream<C>& operator<<(basic_ostream<C>&, signed char); typedef basic_ostream<char> ostream; }
typedef unsigned char byte_t;
typedef signed char s8;
void f(std::ostream& o, unsigned char u, signed char s, byte_t b, s8 t) {
  o << u;
  o << s;
  o << b;
  o << t;
}
XEOF
options3_case "charout.cpp 0" bugprone-unintended-char-ostream-output charout.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:5: 'byte_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
11:5: 's8' (aka 'signed char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
XEOF
options3_case "charout.cpp 1" bugprone-unintended-char-ostream-output charout.cpp "-std=c++17" '{CheckOptions: {bugprone-unintended-char-ostream-output.AllowedTypes: '"'"'byte_t'"'"'}}' <<'XEOF'
11:5: 's8' (aka 'signed char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
8:5: 'unsigned char' passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
9:5: 'signed char' passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
XEOF
options3_case "charout.cpp 2" bugprone-unintended-char-ostream-output charout.cpp "-std=c++17" '{CheckOptions: {bugprone-unintended-char-ostream-output.AllowedTypes: '"'"'unsigned char'"'"'}}' <<'XEOF'
10:5: 'byte_t' (aka 'unsigned char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
11:5: 's8' (aka 'signed char') passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
9:5: 'signed char' passed to 'operator<<' outputs as character instead of integer. cast to 'unsigned int' to print numeric value or cast to 'char' to print as character [bugprone-unintended-char-ostream-output]
XEOF
cat > "$TMP/options3/constc.cpp" <<'XEOF'



struct Obj { int x; }; struct Other { int x; };
int f(Obj in) {
  Obj o{1};
  Other p{2};
  auto l = [](int v) { int w = v; return w; };
  return o.x + p.x + l(in.x);
}
XEOF
options3_case "constc.cpp 0" misc-const-correctness constc.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
6:3: variable 'o' of type 'Obj' can be declared 'const' [misc-const-correctness]
7:3: variable 'p' of type 'Other' can be declared 'const' [misc-const-correctness]
8:24: variable 'w' of type 'int' can be declared 'const' [misc-const-correctness]
8:3: variable 'l' of type '(lambda at constc.cpp:8:12)' can be declared 'const' [misc-const-correctness]
XEOF
options3_case "constc.cpp 1" misc-const-correctness constc.cpp "-std=c++17" '{CheckOptions: {misc-const-correctness.AllowedTypes: '"'"'Obj'"'"'}}' <<'XEOF'
7:3: variable 'p' of type 'Other' can be declared 'const' [misc-const-correctness]
8:24: variable 'w' of type 'int' can be declared 'const' [misc-const-correctness]
8:3: variable 'l' of type '(lambda at constc.cpp:8:12)' can be declared 'const' [misc-const-correctness]
XEOF
options3_case "constc.cpp 2" misc-const-correctness constc.cpp "-std=c++17" '{CheckOptions: {misc-const-correctness.AnalyzeLambdas: '"'"'false'"'"'}}' <<'XEOF'
6:3: variable 'o' of type 'Obj' can be declared 'const' [misc-const-correctness]
7:3: variable 'p' of type 'Other' can be declared 'const' [misc-const-correctness]
8:24: variable 'w' of type 'int' can be declared 'const' [misc-const-correctness]
XEOF
cat > "$TMP/options3/copyinit.cpp" <<'XEOF'


#include <string>
struct Heavy { std::string s; };
struct Holder { const Heavy& get() const; };
void use(const Heavy&);
void f(const Holder& h) {
  const Heavy x = h.get();
  use(x);
}
XEOF
options3_case "copyinit.cpp 0" performance-unnecessary-copy-initialization copyinit.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
8:15: the const qualified variable 'x' of type 'const Heavy' is copy-constructed from a const reference; consider making it a const reference [performance-unnecessary-copy-initialization]
XEOF
options3_case "copyinit.cpp 1" performance-unnecessary-copy-initialization copyinit.cpp "-std=c++17" '{CheckOptions: {performance-unnecessary-copy-initialization.AllowedTypes: '"'"'Big'"'"'}}' <<'XEOF'
8:15: the const qualified variable 'x' of type 'const Heavy' is copy-constructed from a const reference; consider making it a const reference [performance-unnecessary-copy-initialization]
XEOF
cat > "$TMP/options3/nomalloc.cpp" <<'XEOF'





extern "C" { void* malloc(unsigned long); void* calloc(unsigned long, unsigned long); void free(void*); void* realloc(void*, unsigned long); }
void* myalloc(int); void myfree(void*); void* myrealloc(void*, int);
namespace ns { void* grab(int); void* malloc(int); }
void f() {
  void* a = malloc(1);
  void* b = calloc(1, 2);
  void* c = myalloc(1);
  void* d = ns::grab(1);
  void* e = ns::malloc(1);
  free(a);
  myfree(b);
  a = realloc(a, 2);
  a = myrealloc(a, 2);
}
XEOF
options3_case "nomalloc.cpp 0" cppcoreguidelines-no-malloc nomalloc.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
11:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
15:3: do not manage memory manually; use RAII [cppcoreguidelines-no-malloc]
17:7: do not manage memory manually; consider std::vector or std::string [cppcoreguidelines-no-malloc]
XEOF
options3_case "nomalloc.cpp 1" cppcoreguidelines-no-malloc nomalloc.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-no-malloc.Allocations: '"'"'::myalloc;::malloc'"'"'}}' <<'XEOF'
10:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
12:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
15:3: do not manage memory manually; use RAII [cppcoreguidelines-no-malloc]
17:7: do not manage memory manually; consider std::vector or std::string [cppcoreguidelines-no-malloc]
XEOF
options3_case "nomalloc.cpp 2" cppcoreguidelines-no-malloc nomalloc.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-no-malloc.Allocations: '"'"'::ns::grab'"'"'}}' <<'XEOF'
13:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
15:3: do not manage memory manually; use RAII [cppcoreguidelines-no-malloc]
17:7: do not manage memory manually; consider std::vector or std::string [cppcoreguidelines-no-malloc]
XEOF
options3_case "nomalloc.cpp 3" cppcoreguidelines-no-malloc nomalloc.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-no-malloc.Deallocations: '"'"'::myfree'"'"'}}' <<'XEOF'
10:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
11:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
16:3: do not manage memory manually; use RAII [cppcoreguidelines-no-malloc]
17:7: do not manage memory manually; consider std::vector or std::string [cppcoreguidelines-no-malloc]
XEOF
options3_case "nomalloc.cpp 4" cppcoreguidelines-no-malloc nomalloc.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-no-malloc.Reallocations: '"'"'::myrealloc'"'"'}}' <<'XEOF'
10:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
11:13: do not manage memory manually; consider a container or a smart pointer [cppcoreguidelines-no-malloc]
15:3: do not manage memory manually; use RAII [cppcoreguidelines-no-malloc]
18:7: do not manage memory manually; consider std::vector or std::string [cppcoreguidelines-no-malloc]
XEOF
cat > "$TMP/options3/owning.cpp" <<'XEOF'



namespace gsl { template <class T> using owner = T; }
extern "C" { void* malloc(unsigned long); void free(void*); }
int* make_it(); void eat_it(int*);
void f() {
  int* a = make_it();
  eat_it(a);
  void* b = malloc(1);
  free(b);
  gsl::owner<int*> c = make_it();
  eat_it(c);
}
XEOF
options3_case "owning.cpp 0" cppcoreguidelines-owning-memory owning.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:3: initializing non-owner 'void *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
11:3: calling legacy resource function without passing a 'gsl::owner<>' [cppcoreguidelines-owning-memory]
12:3: expected initialization with value of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
XEOF
options3_case "owning.cpp 1" cppcoreguidelines-owning-memory owning.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-owning-memory.LegacyResourceProducers: '"'"'::make_it'"'"'}}' <<'XEOF'
11:3: calling legacy resource function without passing a 'gsl::owner<>' [cppcoreguidelines-owning-memory]
8:3: initializing non-owner 'int *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
XEOF
options3_case "owning.cpp 2" cppcoreguidelines-owning-memory owning.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-owning-memory.LegacyResourceConsumers: '"'"'::eat_it'"'"'}}' <<'XEOF'
10:3: initializing non-owner 'void *' with a newly created 'gsl::owner<>' [cppcoreguidelines-owning-memory]
12:3: expected initialization with value of type 'gsl::owner<>'; got 'int *' [cppcoreguidelines-owning-memory]
9:3: calling legacy resource function without passing a 'gsl::owner<>' [cppcoreguidelines-owning-memory]
XEOF
cat > "$TMP/options3/strlike.cpp" <<'XEOF'




namespace std { template <class C> struct basic_string { int find(const C*) const; int find(C) const; int compare(const basic_string&) const; int rfind(const C*) const; };
typedef basic_string<char> string;
template <class C> struct basic_string_view { int find(const C*) const; int compare(const basic_string_view&) const; }; typedef basic_string_view<char> string_view; }
namespace my { struct Str { int find(const char*) const; int compare(const Str&) const; int find_first_of(const char*) const; int contains(const char*) const; }; struct Other { int find(const char*) const; int compare(const Other&) const; }; }
void f(std::string a, std::string_view v, my::Str m, my::Other o, my::Str* p) {
  a.find("x");
  v.find("y");
  m.find("z");
  m.find_first_of("z");
  m.contains("z");
  o.find("w");
  p->find("q");
  if (a.compare(a)) {}
  if (v.compare(v)) {}
  if (m.compare(m)) {}
  if (o.compare(o)) {}
  if (p->compare(*p) == 0) {}
}
XEOF
options3_case "strlike.cpp 0" performance-faster-string-find,readability-string-compare strlike.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:10: 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
11:10: 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
17:7: do not use 'compare' to test equality of strings; use the string equality operator instead [readability-string-compare]
18:7: do not use 'compare' to test equality of strings; use the string equality operator instead [readability-string-compare]
XEOF
options3_case "strlike.cpp 1" performance-faster-string-find,readability-string-compare strlike.cpp "-std=c++17" '{CheckOptions: {performance-faster-string-find.StringLikeClasses: '"'"'::my::Str;::std::basic_string'"'"'}}' <<'XEOF'
10:10: 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
12:10: 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
13:19: 'find_first_of' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
14:14: 'contains' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
17:7: do not use 'compare' to test equality of strings; use the string equality operator instead [readability-string-compare]
18:7: do not use 'compare' to test equality of strings; use the string equality operator instead [readability-string-compare]
XEOF
options3_case "strlike.cpp 2" performance-faster-string-find,readability-string-compare strlike.cpp "-std=c++17" '{CheckOptions: {readability-string-compare.StringLikeClasses: '"'"'::my::Str'"'"'}}' <<'XEOF'
10:10: 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
11:10: 'find' called with a string literal consisting of a single character; consider using the more efficient overload accepting a character [performance-faster-string-find]
19:7: do not use 'compare' to test equality of strings; use the string equality operator instead [readability-string-compare]
21:7: do not use 'compare' to test equality of strings; use the string equality operator instead [readability-string-compare]
XEOF
cat > "$TMP/options3/throwing.cpp" <<'XEOF'



struct Obj { Obj() { throw 1; } };
struct Other { Other() {} };
namespace ns { struct In { In() {} }; }
Obj a;
Other b;
ns::In c;
int thr() { return 1; }
int d = thr();
XEOF
options3_case "throwing.cpp 0" bugprone-throwing-static-initialization throwing.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:5: initialization of 'd' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
7:5: initialization of 'a' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
8:7: initialization of 'b' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
9:8: initialization of 'c' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
XEOF
options3_case "throwing.cpp 1" bugprone-throwing-static-initialization throwing.cpp "-std=c++17" '{CheckOptions: {bugprone-throwing-static-initialization.AllowedTypes: '"'"'^Obj$'"'"'}}' <<'XEOF'
11:5: initialization of 'd' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
8:7: initialization of 'b' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
9:8: initialization of 'c' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
XEOF
options3_case "throwing.cpp 2" bugprone-throwing-static-initialization throwing.cpp "-std=c++17" '{CheckOptions: {bugprone-throwing-static-initialization.AllowedTypes: '"'"'ns::'"'"'}}' <<'XEOF'
11:5: initialization of 'd' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
7:5: initialization of 'a' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
8:7: initialization of 'b' with static storage duration may throw an exception that cannot be caught [bugprone-throwing-static-initialization]
XEOF
cat > "$TMP/options3/unsafecpp.cpp" <<'XEOF'



namespace ns { void bad(); void rex(); void ok(); }
void f() {
  ns::bad();
  ns::rex();
  ns::ok();
  auto p = &ns::bad;
  using namespace ns;
  bad();
}
XEOF
options3_case "unsafecpp.cpp 0" bugprone-unsafe-functions unsafecpp.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
XEOF
options3_case "unsafecpp.cpp 2" bugprone-unsafe-functions unsafecpp.cpp "-std=c++17" '{CheckOptions: {bugprone-unsafe-functions.ReportDefaultFunctions: '"'"'false'"'"'}}' <<'XEOF'
XEOF
cat > "$TMP/options3/susp.cpp" <<'XEOF'























void f0(int alpha, int omega);
void g0(int omega, int alpha) { f0(omega, alpha); }
void f1(int len, int num);
void g1(int length, int number) { f1(length, number); }
void f2(int frame, int quality);
void g2(int qualityFactor, int frameIdx) { f2(qualityFactor, frameIdx); }
void f3(int rowCount, int widthValue);
void g3(int maxWidthValue, int theRowCount) { f3(maxWidthValue, theRowCount); }
void f4(int leftmost, int bottomline);
void g4(int xbottomlinex, int yleftmosty) { f4(xbottomlinex, yleftmosty); }
void f5(int source, int target);
void g5(int targey, int sourse) { f5(targey, sourse); }
void f6(int martha, int dwayne);
void g6(int duane, int marhta) { f6(duane, marhta); }
void f7(int nightly, int contact);
void g7(int contract, int nighty) { f7(contract, nighty); }
void f8(int ab, int cd);
void g8(int cd, int ab) { f8(cd, ab); }
void f9(int srcBuffer, int dstBuffer);
void g9(int dst_buffer, int src_buffer) { f9(dst_buffer, src_buffer); }
void h(int leftmost, int bottomline);
void k(int btm, int lft) { h(btm, lft); }
void m0(int value, int index);
void n0(int indexOfIt, int valueOfIt) { m0(indexOfIt, valueOfIt); }
void m1(int valueLeft, int valueRight);
void n1(int valueRght, int valueLft) { m1(valueRght, valueLft); }
void m2(int first, int second);
void n2(int secondary, int firstly) { m2(secondary, firstly); }
XEOF
options3_case "susp.cpp 0" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 1" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Equality: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 2" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Abbreviation: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 3" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Prefix: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 4" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Suffix: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 5" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Substring: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 6" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Levenshtein: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 7" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.JaroWinkler: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 8" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Dice: '"'"'false'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 9" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.PrefixDissimilarBelow: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 10" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.PrefixDissimilarBelow: '"'"'100'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 11" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.PrefixSimilarAbove: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 12" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.PrefixSimilarAbove: '"'"'99'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 13" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SuffixDissimilarBelow: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 14" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SuffixDissimilarBelow: '"'"'100'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 15" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SuffixSimilarAbove: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 16" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SuffixSimilarAbove: '"'"'99'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 17" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SubstringDissimilarBelow: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 18" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SubstringDissimilarBelow: '"'"'100'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 19" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SubstringSimilarAbove: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
45:28: 1st argument 'btm' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'lft' (passed to 'bottomline') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 20" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.SubstringSimilarAbove: '"'"'99'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 21" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.LevenshteinDissimilarBelow: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 22" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.LevenshteinDissimilarBelow: '"'"'100'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 23" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.LevenshteinSimilarAbove: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
27:35: 1st argument 'length' (passed to 'len') looks like it might be swapped with the 2nd, 'number' (passed to 'num') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
45:28: 1st argument 'btm' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'lft' (passed to 'bottomline') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 24" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.LevenshteinSimilarAbove: '"'"'99'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 25" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.JaroWinklerDissimilarBelow: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 26" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.JaroWinklerDissimilarBelow: '"'"'100'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 27" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.JaroWinklerSimilarAbove: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
45:28: 1st argument 'btm' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'lft' (passed to 'bottomline') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 28" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.JaroWinklerSimilarAbove: '"'"'99'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 29" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.DiceDissimilarBelow: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 30" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.DiceDissimilarBelow: '"'"'100'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 31" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.DiceSimilarAbove: '"'"'0'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
45:28: 1st argument 'btm' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'lft' (passed to 'bottomline') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 32" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.DiceSimilarAbove: '"'"'99'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 33" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.MinimumIdentifierNameLength: '"'"'2'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
41:27: 1st argument 'cd' (passed to 'ab') looks like it might be swapped with the 2nd, 'ab' (passed to 'cd') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 34" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.MinimumIdentifierNameLength: '"'"'6'"'"'}}' <<'XEOF'
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
XEOF
options3_case "susp.cpp 35" readability-suspicious-call-argument susp.cpp "-std=c++17" '{CheckOptions: {readability-suspicious-call-argument.Abbreviations: '"'"'lft=leftmost;btm=bottomline'"'"'}}' <<'XEOF'
25:33: 1st argument 'omega' (passed to 'alpha') looks like it might be swapped with the 2nd, 'alpha' (passed to 'omega') [readability-suspicious-call-argument]
29:44: 1st argument 'qualityFactor' (passed to 'frame') looks like it might be swapped with the 2nd, 'frameIdx' (passed to 'quality') [readability-suspicious-call-argument]
31:47: 1st argument 'maxWidthValue' (passed to 'rowCount') looks like it might be swapped with the 2nd, 'theRowCount' (passed to 'widthValue') [readability-suspicious-call-argument]
33:45: 1st argument 'xbottomlinex' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'yleftmosty' (passed to 'bottomline') [readability-suspicious-call-argument]
35:35: 1st argument 'targey' (passed to 'source') looks like it might be swapped with the 2nd, 'sourse' (passed to 'target') [readability-suspicious-call-argument]
37:34: 1st argument 'duane' (passed to 'martha') looks like it might be swapped with the 2nd, 'marhta' (passed to 'dwayne') [readability-suspicious-call-argument]
39:37: 1st argument 'contract' (passed to 'nightly') looks like it might be swapped with the 2nd, 'nighty' (passed to 'contact') [readability-suspicious-call-argument]
43:43: 1st argument 'dst_buffer' (passed to 'srcBuffer') looks like it might be swapped with the 2nd, 'src_buffer' (passed to 'dstBuffer') [readability-suspicious-call-argument]
45:28: 1st argument 'btm' (passed to 'leftmost') looks like it might be swapped with the 2nd, 'lft' (passed to 'bottomline') [readability-suspicious-call-argument]
47:41: 1st argument 'indexOfIt' (passed to 'value') looks like it might be swapped with the 2nd, 'valueOfIt' (passed to 'index') [readability-suspicious-call-argument]
49:40: 1st argument 'valueRght' (passed to 'valueLeft') looks like it might be swapped with the 2nd, 'valueLft' (passed to 'valueRight') [readability-suspicious-call-argument]
51:39: 1st argument 'secondary' (passed to 'first') looks like it might be swapped with the 2nd, 'firstly' (passed to 'second') [readability-suspicious-call-argument]
XEOF
cat > "$TMP/options3/cppoverride.cpp" <<'XEOF'





struct B { virtual ~B(); virtual void a(); virtual void b(); virtual void c(); virtual void d(); virtual void e(); };
struct D : B {
  ~D();
  void a() override final;
  virtual void b() override;
  virtual void c() final;
  virtual void d();
  void e();
};
template <class T> struct TB { virtual void f(); virtual void g(T); };
template <class T> struct TD : TB<T> { void f(); virtual void g(T) override; };
TD<int> inst;
template <class T> struct U : T { void a(); virtual void b(); };
U<B> u;
XEOF
options3_case "cppoverride.cpp 4" cppcoreguidelines-explicit-virtual-functions cppoverride.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-explicit-virtual-functions.IgnoreTemplateInstantiations: '"'"'true'"'"'}}' <<'XEOF'
10:16: 'virtual' is redundant since the function is already declared 'override' [cppcoreguidelines-explicit-virtual-functions]
11:16: 'virtual' is redundant since the function is already declared 'final' [cppcoreguidelines-explicit-virtual-functions]
12:16: prefer using 'override' or (rarely) 'final' instead of 'virtual' [cppcoreguidelines-explicit-virtual-functions]
13:8: annotate this function with 'override' or (rarely) 'final' [cppcoreguidelines-explicit-virtual-functions]
16:63: 'virtual' is redundant since the function is already declared 'override' [cppcoreguidelines-explicit-virtual-functions]
8:3: annotate this function with 'override' or (rarely) 'final' [cppcoreguidelines-explicit-virtual-functions]
9:8: 'override' is redundant since the function is already declared 'final' [cppcoreguidelines-explicit-virtual-functions]
XEOF
cat > "$TMP/options3/llvmqauto.cpp" <<'XEOF'



#include <vector>
typedef int* IP;
using CIP = const int*;
int* get(); const int* cget(); IP alias(); CIP calias(); int* const gc();
void f(std::vector<int>& v) {
  auto a = get();
  auto b = cget();
  auto c = alias();
  auto d = calias();
  auto* e = cget();
  const auto g = get();
  auto it = v.begin();
  const auto h = alias();
  auto* i = calias();
  volatile auto j = get();
  auto &r = *get();
  auto k = &v[0];
  for (auto p : std::vector<const char*>{}) {}
}
XEOF
options3_case "llvmqauto.cpp 0" llvm-qualified-auto llvmqauto.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:3: 'auto b' can be declared as 'const auto *b' [llvm-qualified-auto]
11:3: 'auto c' can be declared as 'auto *c' [llvm-qualified-auto]
12:3: 'auto d' can be declared as 'const auto *d' [llvm-qualified-auto]
14:3: 'const auto g' can be declared as 'auto *const g' [llvm-qualified-auto]
16:3: 'const auto h' can be declared as 'auto *const h' [llvm-qualified-auto]
18:3: 'volatile auto j' can be declared as 'auto *volatile j' [llvm-qualified-auto]
20:3: 'auto k' can be declared as 'auto *k' [llvm-qualified-auto]
21:8: 'auto p' can be declared as 'const auto *p' [llvm-qualified-auto]
9:3: 'auto a' can be declared as 'auto *a' [llvm-qualified-auto]
XEOF
options3_case "llvmqauto.cpp 1" llvm-qualified-auto llvmqauto.cpp "-std=c++17" '{CheckOptions: {llvm-qualified-auto.AddConstToQualified: '"'"'false'"'"'}}' <<'XEOF'
10:3: 'auto b' can be declared as 'const auto *b' [llvm-qualified-auto]
11:3: 'auto c' can be declared as 'auto *c' [llvm-qualified-auto]
12:3: 'auto d' can be declared as 'const auto *d' [llvm-qualified-auto]
14:3: 'const auto g' can be declared as 'auto *const g' [llvm-qualified-auto]
16:3: 'const auto h' can be declared as 'auto *const h' [llvm-qualified-auto]
18:3: 'volatile auto j' can be declared as 'auto *volatile j' [llvm-qualified-auto]
20:3: 'auto k' can be declared as 'auto *k' [llvm-qualified-auto]
21:8: 'auto p' can be declared as 'const auto *p' [llvm-qualified-auto]
9:3: 'auto a' can be declared as 'auto *a' [llvm-qualified-auto]
XEOF
options3_case "llvmqauto.cpp 2" llvm-qualified-auto llvmqauto.cpp "-std=c++17" '{CheckOptions: {llvm-qualified-auto.IgnoreAliasing: '"'"'false'"'"'}}' <<'XEOF'
10:3: 'auto b' can be declared as 'const auto *b' [llvm-qualified-auto]
14:3: 'const auto g' can be declared as 'auto *const g' [llvm-qualified-auto]
18:3: 'volatile auto j' can be declared as 'auto *volatile j' [llvm-qualified-auto]
20:3: 'auto k' can be declared as 'auto *k' [llvm-qualified-auto]
21:8: 'auto p' can be declared as 'const auto *p' [llvm-qualified-auto]
9:3: 'auto a' can be declared as 'auto *a' [llvm-qualified-auto]
XEOF
cat > "$TMP/options3/override.cpp" <<'XEOF'





struct B { virtual ~B(); virtual void a(); virtual void b(); virtual void c(); virtual void d(); virtual void e(); };
struct D : B {
  ~D();
  void a() override final;
  virtual void b() override;
  virtual void c() final;
  virtual void d();
  void e();
};
template <class T> struct TB { virtual void f(); virtual void g(T); };
template <class T> struct TD : TB<T> { void f(); virtual void g(T) override; };
TD<int> inst;
template <class T> struct U : T { void a(); virtual void b(); };
U<B> u;
XEOF
options3_case "override.cpp 4" modernize-use-override override.cpp "-std=c++17" '{CheckOptions: {modernize-use-override.IgnoreTemplateInstantiations: '"'"'true'"'"'}}' <<'XEOF'
10:16: 'virtual' is redundant since the function is already declared 'override' [modernize-use-override]
11:16: 'virtual' is redundant since the function is already declared 'final' [modernize-use-override]
12:16: prefer using 'override' or (rarely) 'final' instead of 'virtual' [modernize-use-override]
13:8: annotate this function with 'override' or (rarely) 'final' [modernize-use-override]
16:63: 'virtual' is redundant since the function is already declared 'override' [modernize-use-override]
8:3: annotate this function with 'override' or (rarely) 'final' [modernize-use-override]
9:8: 'override' is redundant since the function is already declared 'final' [modernize-use-override]
XEOF
cat > "$TMP/options3/qauto.cpp" <<'XEOF'



#include <vector>
typedef int* IP;
using CIP = const int*;
int* get(); const int* cget(); IP alias(); CIP calias(); int* const gc();
void f(std::vector<int>& v) {
  auto a = get();
  auto b = cget();
  auto c = alias();
  auto d = calias();
  auto* e = cget();
  const auto g = get();
  auto it = v.begin();
  const auto h = alias();
  auto* i = calias();
  volatile auto j = get();
  auto &r = *get();
  auto k = &v[0];
  for (auto p : std::vector<const char*>{}) {}
}
XEOF
options3_case "qauto.cpp 0" readability-qualified-auto qauto.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:3: 'auto b' can be declared as 'const auto *b' [readability-qualified-auto]
11:3: 'auto c' can be declared as 'auto *c' [readability-qualified-auto]
12:3: 'auto d' can be declared as 'const auto *d' [readability-qualified-auto]
13:3: 'auto *e' can be declared as 'const auto *e' [readability-qualified-auto]
14:3: 'const auto g' can be declared as 'auto *const g' [readability-qualified-auto]
16:3: 'const auto h' can be declared as 'auto *const h' [readability-qualified-auto]
17:3: 'auto *i' can be declared as 'const auto *i' [readability-qualified-auto]
18:3: 'volatile auto j' can be declared as 'auto *volatile j' [readability-qualified-auto]
20:3: 'auto k' can be declared as 'auto *k' [readability-qualified-auto]
21:8: 'auto p' can be declared as 'const auto *p' [readability-qualified-auto]
9:3: 'auto a' can be declared as 'auto *a' [readability-qualified-auto]
XEOF
options3_case "qauto.cpp 1" readability-qualified-auto qauto.cpp "-std=c++17" '{CheckOptions: {readability-qualified-auto.AddConstToQualified: '"'"'false'"'"'}}' <<'XEOF'
10:3: 'auto b' can be declared as 'const auto *b' [readability-qualified-auto]
11:3: 'auto c' can be declared as 'auto *c' [readability-qualified-auto]
12:3: 'auto d' can be declared as 'const auto *d' [readability-qualified-auto]
14:3: 'const auto g' can be declared as 'auto *const g' [readability-qualified-auto]
16:3: 'const auto h' can be declared as 'auto *const h' [readability-qualified-auto]
18:3: 'volatile auto j' can be declared as 'auto *volatile j' [readability-qualified-auto]
20:3: 'auto k' can be declared as 'auto *k' [readability-qualified-auto]
21:8: 'auto p' can be declared as 'const auto *p' [readability-qualified-auto]
9:3: 'auto a' can be declared as 'auto *a' [readability-qualified-auto]
XEOF
options3_case "qauto.cpp 2" readability-qualified-auto qauto.cpp "-std=c++17" '{CheckOptions: {readability-qualified-auto.IgnoreAliasing: '"'"'false'"'"'}}' <<'XEOF'
10:3: 'auto b' can be declared as 'const auto *b' [readability-qualified-auto]
13:3: 'auto *e' can be declared as 'const auto *e' [readability-qualified-auto]
14:3: 'const auto g' can be declared as 'auto *const g' [readability-qualified-auto]
17:3: 'auto *i' can be declared as 'const auto *i' [readability-qualified-auto]
18:3: 'volatile auto j' can be declared as 'auto *volatile j' [readability-qualified-auto]
20:3: 'auto k' can be declared as 'auto *k' [readability-qualified-auto]
21:8: 'auto p' can be declared as 'const auto *p' [readability-qualified-auto]
9:3: 'auto a' can be declared as 'auto *a' [readability-qualified-auto]
XEOF
