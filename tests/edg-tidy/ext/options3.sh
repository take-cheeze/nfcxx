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
options3_case "redinit.cpp 1" readability-redundant-member-init redinit.cpp "-std=c++17" '{CheckOptions: {readability-redundant-member-init.IgnoreMacros: '"'"'true'"'"'}}' <<'XEOF'
12:25: initializer for base class 'Base' is redundant [readability-redundant-member-init]
12:33: initializer for member 'm' is redundant [readability-redundant-member-init]
12:54: initializer for base class 'Base' is redundant [readability-redundant-member-init]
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
cat > "$TMP/options3/dataptr.cpp" <<'XEOF'



#include <string>
#include <vector>
namespace my { struct C { char* data(); char& operator[](int); }; }
void f(std::string s, std::vector<int> v, my::C c) {
  auto a = &s[0];
  auto b = &v[0];
  auto d = &c[0];
}
XEOF
options3_case "dataptr.cpp 0" readability-container-data-pointer dataptr.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:12: 'data' should be used for accessing the data pointer instead of taking the address of the 0-th element [readability-container-data-pointer]
8:12: 'data' should be used for accessing the data pointer instead of taking the address of the 0-th element [readability-container-data-pointer]
9:12: 'data' should be used for accessing the data pointer instead of taking the address of the 0-th element [readability-container-data-pointer]
XEOF
options3_case "dataptr.cpp 1" readability-container-data-pointer dataptr.cpp "-std=c++17" '{CheckOptions: {readability-container-data-pointer.IgnoredContainers: '"'"'::std::vector'"'"'}}' <<'XEOF'
10:12: 'data' should be used for accessing the data pointer instead of taking the address of the 0-th element [readability-container-data-pointer]
8:12: 'data' should be used for accessing the data pointer instead of taking the address of the 0-th element [readability-container-data-pointer]
XEOF
options3_case "dataptr.cpp 2" readability-container-data-pointer dataptr.cpp "-std=c++17" '{CheckOptions: {readability-container-data-pointer.IgnoredContainers: '"'"'::my::.*;^::std::basic_string$'"'"'}}' <<'XEOF'
9:12: 'data' should be used for accessing the data pointer instead of taking the address of the 0-th element [readability-container-data-pointer]
XEOF
cat > "$TMP/options3/globals2.cpp" <<'XEOF'


static int a;
namespace { int b; namespace { int c; } }
int d;
struct S { static int f; };
thread_local static int h;
XEOF
options3_case "globals2.cpp 0" cppcoreguidelines-avoid-non-const-global-variables globals2.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
3:12: variable 'a' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
4:17: variable 'b' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
4:36: variable 'c' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
5:5: variable 'd' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
7:25: variable 'h' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
XEOF
options3_case "globals2.cpp 1" cppcoreguidelines-avoid-non-const-global-variables globals2.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-avoid-non-const-global-variables.AllowInternalLinkage: '"'"'true'"'"'}}' <<'XEOF'
5:5: variable 'd' is non-const and globally accessible, consider making it const [cppcoreguidelines-avoid-non-const-global-variables]
XEOF
cat > "$TMP/options3/idlen.cpp" <<'XEOF'




struct P { int a, b; };
void f(P p) {
  auto [q, w] = p;
  auto [_, zz] = p;
  int x = q + w;
}
void g(int n) { int y = n; }
XEOF
options3_case "idlen.cpp 0" readability-identifier-length idlen.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:21: variable name 'y' is too short, expected at least 3 characters [readability-identifier-length]
6:10: parameter name 'p' is too short, expected at least 3 characters [readability-identifier-length]
7:12: binding variable name 'w' is too short, expected at least 2 characters [readability-identifier-length]
7:9: binding variable name 'q' is too short, expected at least 2 characters [readability-identifier-length]
9:7: variable name 'x' is too short, expected at least 3 characters [readability-identifier-length]
XEOF
options3_case "idlen.cpp 1" readability-identifier-length idlen.cpp "-std=c++17" '{CheckOptions: {readability-identifier-length.MinimumBindingNameLength: '"'"'3'"'"'}}' <<'XEOF'
11:21: variable name 'y' is too short, expected at least 3 characters [readability-identifier-length]
6:10: parameter name 'p' is too short, expected at least 3 characters [readability-identifier-length]
7:12: binding variable name 'w' is too short, expected at least 3 characters [readability-identifier-length]
7:9: binding variable name 'q' is too short, expected at least 3 characters [readability-identifier-length]
8:12: binding variable name 'zz' is too short, expected at least 3 characters [readability-identifier-length]
9:7: variable name 'x' is too short, expected at least 3 characters [readability-identifier-length]
XEOF
options3_case "idlen.cpp 2" readability-identifier-length idlen.cpp "-std=c++17" '{CheckOptions: {readability-identifier-length.IgnoredBindingNames: '"'"'^q$'"'"'}}' <<'XEOF'
11:21: variable name 'y' is too short, expected at least 3 characters [readability-identifier-length]
6:10: parameter name 'p' is too short, expected at least 3 characters [readability-identifier-length]
7:12: binding variable name 'w' is too short, expected at least 2 characters [readability-identifier-length]
8:9: binding variable name '_' is too short, expected at least 2 characters [readability-identifier-length]
9:7: variable name 'x' is too short, expected at least 3 characters [readability-identifier-length]
XEOF
cat > "$TMP/options3/mt.cpp" <<'XEOF'


extern "C" { int rand(); char* getenv(const char*); void exit(int); int sigprocmask(int, const void*, void*); char* asctime(const void*); void* fopen(const char*, const char*); int argp_help(); int* localtime(const long*); char* basename(char*); void endutxent(); int getc_unlocked(void*); }
void f() { rand(); getenv("x"); exit(1); sigprocmask(0,0,0); asctime(0); fopen("a","r"); argp_help(); localtime(0); basename(0); endutxent(); getc_unlocked(0); }
XEOF
options3_case "mt.cpp 0" concurrency-mt-unsafe mt.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
4:103: function is not thread safe [concurrency-mt-unsafe]
4:117: function is not thread safe [concurrency-mt-unsafe]
4:12: function is not thread safe [concurrency-mt-unsafe]
4:130: function is not thread safe [concurrency-mt-unsafe]
4:143: function is not thread safe [concurrency-mt-unsafe]
4:20: function is not thread safe [concurrency-mt-unsafe]
4:33: function is not thread safe [concurrency-mt-unsafe]
4:42: function is not thread safe [concurrency-mt-unsafe]
4:62: function is not thread safe [concurrency-mt-unsafe]
4:90: function is not thread safe [concurrency-mt-unsafe]
XEOF
options3_case "mt.cpp 1" concurrency-mt-unsafe mt.cpp "-std=c++17" '{CheckOptions: {concurrency-mt-unsafe.FunctionSet: '"'"'posix'"'"'}}' <<'XEOF'
4:103: function is not thread safe [concurrency-mt-unsafe]
4:117: function is not thread safe [concurrency-mt-unsafe]
4:12: function is not thread safe [concurrency-mt-unsafe]
4:130: function is not thread safe [concurrency-mt-unsafe]
4:143: function is not thread safe [concurrency-mt-unsafe]
4:20: function is not thread safe [concurrency-mt-unsafe]
4:62: function is not thread safe [concurrency-mt-unsafe]
XEOF
options3_case "mt.cpp 2" concurrency-mt-unsafe mt.cpp "-std=c++17" '{CheckOptions: {concurrency-mt-unsafe.FunctionSet: '"'"'glibc'"'"'}}' <<'XEOF'
4:103: function is not thread safe [concurrency-mt-unsafe]
4:130: function is not thread safe [concurrency-mt-unsafe]
4:33: function is not thread safe [concurrency-mt-unsafe]
4:42: function is not thread safe [concurrency-mt-unsafe]
4:62: function is not thread safe [concurrency-mt-unsafe]
4:90: function is not thread safe [concurrency-mt-unsafe]
XEOF
cat > "$TMP/options3/rawstr.cpp" <<'XEOF'


const char* a = "a\"b";
const char* b = "\\\\\\";
const char* c = "\\d+\\.\\d+";
const char* d = "say \"hi\" and \"bye\" and \"x\"";
const char* e = "\"";
XEOF
options3_case "rawstr.cpp 0" modernize-raw-string-literal rawstr.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
4:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
5:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
6:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
XEOF
options3_case "rawstr.cpp 1" modernize-raw-string-literal rawstr.cpp "-std=c++17" '{CheckOptions: {modernize-raw-string-literal.ReplaceShorterLiterals: '"'"'true'"'"'}}' <<'XEOF'
3:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
4:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
5:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
6:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
7:17: escaped string literal can be written as a raw string literal [modernize-raw-string-literal]
XEOF
cat > "$TMP/options3/reset.cpp" <<'XEOF'



#include <memory>
struct R { void reset(); };
namespace my { template <class T> struct Ptr { void reset(T* p = nullptr); T* operator->() const; T& operator*() const; }; }
void f(std::unique_ptr<R> a, std::shared_ptr<R> b, my::Ptr<R> c) {
  a.reset();
  b.reset();
  c.reset();
  a->reset();
  c->reset();
}
XEOF
options3_case "reset.cpp 0" readability-ambiguous-smartptr-reset-call reset.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:3: ambiguous call to 'reset()' on a pointee of a smart pointer, prefer more explicit approach [readability-ambiguous-smartptr-reset-call]
8:3: ambiguous call to 'reset()' on a smart pointer with pointee that also has a 'reset()' method, prefer more explicit approach [readability-ambiguous-smartptr-reset-call]
9:3: ambiguous call to 'reset()' on a smart pointer with pointee that also has a 'reset()' method, prefer more explicit approach [readability-ambiguous-smartptr-reset-call]
XEOF
options3_case "reset.cpp 1" readability-ambiguous-smartptr-reset-call reset.cpp "-std=c++17" '{CheckOptions: {readability-ambiguous-smartptr-reset-call.SmartPointers: '"'"'::my::Ptr'"'"'}}' <<'XEOF'
10:3: ambiguous call to 'reset()' on a smart pointer with pointee that also has a 'reset()' method, prefer more explicit approach [readability-ambiguous-smartptr-reset-call]
12:3: ambiguous call to 'reset()' on a pointee of a smart pointer, prefer more explicit approach [readability-ambiguous-smartptr-reset-call]
XEOF
options3_case "reset.cpp 2" readability-ambiguous-smartptr-reset-call reset.cpp "-std=c++17" '{CheckOptions: {readability-ambiguous-smartptr-reset-call.SmartPointers: '"'"'::std::unique_ptr'"'"'}}' <<'XEOF'
11:3: ambiguous call to 'reset()' on a pointee of a smart pointer, prefer more explicit approach [readability-ambiguous-smartptr-reset-call]
8:3: ambiguous call to 'reset()' on a smart pointer with pointee that also has a 'reset()' method, prefer more explicit approach [readability-ambiguous-smartptr-reset-call]
XEOF
cat > "$TMP/options3/sizeempty.cpp" <<'XEOF'



#include <array>
#include <vector>
namespace my { struct C { int size() const; bool empty() const; bool operator==(const C&) const; C(); }; }
void f(std::vector<int> v, my::C c, std::array<int, 3> a) {
  if (v == std::vector<int>()) {}


  if (c.size() == 0) {}
  if (a.size() == 0) {}
  if (a == std::array<int, 3>()) {}
}
XEOF
options3_case "sizeempty.cpp 0" readability-container-size-empty sizeempty.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:7: the 'empty' method should be used to check for emptiness instead of 'size' [readability-container-size-empty]
12:7: the 'empty' method should be used to check for emptiness instead of 'size' [readability-container-size-empty]
8:7: the 'empty' method should be used to check for emptiness instead of comparing to an empty object [readability-container-size-empty]
XEOF
options3_case "sizeempty.cpp 1" readability-container-size-empty sizeempty.cpp "-std=c++17" '{CheckOptions: {readability-container-size-empty.ExcludedComparisonTypes: '"'"'::my::C'"'"'}}' <<'XEOF'
11:7: the 'empty' method should be used to check for emptiness instead of 'size' [readability-container-size-empty]
12:7: the 'empty' method should be used to check for emptiness instead of 'size' [readability-container-size-empty]
13:7: the 'empty' method should be used to check for emptiness instead of comparing to an empty object [readability-container-size-empty]
8:7: the 'empty' method should be used to check for emptiness instead of comparing to an empty object [readability-container-size-empty]
XEOF
options3_case "sizeempty.cpp 2" readability-container-size-empty sizeempty.cpp "-std=c++17" '{CheckOptions: {readability-container-size-empty.ExcludedComparisonTypes: '"'"''"'"'}}' <<'XEOF'
11:7: the 'empty' method should be used to check for emptiness instead of 'size' [readability-container-size-empty]
12:7: the 'empty' method should be used to check for emptiness instead of 'size' [readability-container-size-empty]
13:7: the 'empty' method should be used to check for emptiness instead of comparing to an empty object [readability-container-size-empty]
8:7: the 'empty' method should be used to check for emptiness instead of comparing to an empty object [readability-container-size-empty]
XEOF
cat > "$TMP/options3/staticacc.cpp" <<'XEOF'


namespace a { namespace b { struct S { static int x; struct T { static void f(); }; }; } }
struct G { static int y; };
void g(a::b::S s, a::b::S::T t, G h) {
  s.x = 1;
  t.f();
  h.y = 2;
}
XEOF
options3_case "staticacc.cpp 0" readability-static-accessed-through-instance staticacc.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
6:3: static member accessed through instance [readability-static-accessed-through-instance]
7:3: static member accessed through instance [readability-static-accessed-through-instance]
8:3: static member accessed through instance [readability-static-accessed-through-instance]
XEOF
options3_case "staticacc.cpp 1" readability-static-accessed-through-instance staticacc.cpp "-std=c++17" '{CheckOptions: {readability-static-accessed-through-instance.NameSpecifierNestingThreshold: '"'"'0'"'"'}}' <<'XEOF'
6:3: static member accessed through instance [readability-static-accessed-through-instance]
7:3: static member accessed through instance [readability-static-accessed-through-instance]
8:3: static member accessed through instance [readability-static-accessed-through-instance]
XEOF
options3_case "staticacc.cpp 2" readability-static-accessed-through-instance staticacc.cpp "-std=c++17" '{CheckOptions: {readability-static-accessed-through-instance.NameSpecifierNestingThreshold: '"'"'1'"'"'}}' <<'XEOF'
6:3: static member accessed through instance [readability-static-accessed-through-instance]
7:3: static member accessed through instance [readability-static-accessed-through-instance]
8:3: static member accessed through instance [readability-static-accessed-through-instance]
XEOF
cat > "$TMP/options3/strinit.cpp" <<'XEOF'



#include <string>
#include <string_view>
namespace my { struct Str { Str(); Str(const char*); }; }
void f() {
  std::string a = "";


  my::Str c = "";
  std::string d("");
  my::Str e("");
}
XEOF
options3_case "strinit.cpp 0" readability-redundant-string-init strinit.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
12:15: redundant string initialization [readability-redundant-string-init]
8:15: redundant string initialization [readability-redundant-string-init]
XEOF
options3_case "strinit.cpp 1" readability-redundant-string-init strinit.cpp "-std=c++17" '{CheckOptions: {readability-redundant-string-init.StringNames: '"'"'::my::Str'"'"'}}' <<'XEOF'
11:11: redundant string initialization [readability-redundant-string-init]
13:11: redundant string initialization [readability-redundant-string-init]
XEOF
options3_case "strinit.cpp 2" readability-redundant-string-init strinit.cpp "-std=c++17" '{CheckOptions: {readability-redundant-string-init.StringNames: '"'"'::std::basic_string'"'"'}}' <<'XEOF'
12:15: redundant string initialization [readability-redundant-string-init]
8:15: redundant string initialization [readability-redundant-string-init]
XEOF
cat > "$TMP/options3/subscript.cpp" <<'XEOF'



#include <string>
#include <vector>
namespace my { struct Buf { char* data(); char& operator[](int); }; }
void f(std::string s, std::vector<int> v, my::Buf b) {
  s.data()[0] = 'a';
  v.data()[0] = 1;
  b.data()[0] = 'a';
}
XEOF
options3_case "subscript.cpp 0" readability-simplify-subscript-expr subscript.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
8:5: accessing an element of the container does not require a call to 'data()'; did you mean to use 'operator[]'? [readability-simplify-subscript-expr]
9:5: accessing an element of the container does not require a call to 'data()'; did you mean to use 'operator[]'? [readability-simplify-subscript-expr]
XEOF
options3_case "subscript.cpp 1" readability-simplify-subscript-expr subscript.cpp "-std=c++17" '{CheckOptions: {readability-simplify-subscript-expr.Types: '"'"'::my::Buf'"'"'}}' <<'XEOF'
10:5: accessing an element of the container does not require a call to 'data()'; did you mean to use 'operator[]'? [readability-simplify-subscript-expr]
XEOF
options3_case "subscript.cpp 2" readability-simplify-subscript-expr subscript.cpp "-std=c++17" '{CheckOptions: {readability-simplify-subscript-expr.Types: '"'"'::std::vector'"'"'}}' <<'XEOF'
9:5: accessing an element of the container does not require a call to 'data()'; did you mean to use 'operator[]'? [readability-simplify-subscript-expr]
XEOF
cat > "$TMP/options3/todo.cpp" <<'XEOF'


// TODO: x
// TODO(bob): y
// TODO - z
// TODO: b/12345 - w
// todo: q
// TODO : sp
// FIXME: f
int a;
XEOF
options3_case "todo.cpp 0" google-readability-todo todo.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
3:1: missing username/bug in TODO [google-readability-todo]
5:1: missing username/bug in TODO [google-readability-todo]
8:1: missing username/bug in TODO [google-readability-todo]
XEOF
options3_case "todo.cpp 1" google-readability-todo todo.cpp "-std=c++17" '{CheckOptions: {google-readability-todo.Style: '"'"'Parentheses'"'"'}}' <<'XEOF'
3:1: missing username/bug in TODO [google-readability-todo]
5:1: missing username/bug in TODO [google-readability-todo]
8:1: missing username/bug in TODO [google-readability-todo]
XEOF
cat > "$TMP/options3/argc.cpp" <<'XEOF'


struct T { T(); int a; };
void f(bool flag, T value);
void g() {
  f(true, T(/*x*/));

  f(/*flag=*/true, T());
}
XEOF
options3_case "argc.cpp 0" bugprone-argument-comment argc.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
XEOF
options3_case "argc.cpp 1" bugprone-argument-comment argc.cpp "-std=c++17" '{CheckOptions: {bugprone-argument-comment.CommentBoolLiterals: '"'"'true'"'"'}}' <<'XEOF'
6:5: argument comment missing for literal argument 'flag' [bugprone-argument-comment]
XEOF
cat > "$TMP/options3/assert.cpp" <<'XEOF'




#include <cassert>
#define my_assert(x) assert(x)
int bump(); struct S { int m(); int c() const; };
void f(int i, S s) {
  assert(i++);
  my_assert(i = 2);
  assert(bump());
  assert(s.m());
  assert(s.c());
}
XEOF
options3_case "assert.cpp 0" bugprone-assert-side-effect assert.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
9:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
XEOF
options3_case "assert.cpp 1" bugprone-assert-side-effect assert.cpp "-std=c++17" '{CheckOptions: {bugprone-assert-side-effect.AssertMacros: '"'"'my_assert,assert'"'"'}}' <<'XEOF'
10:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
9:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
XEOF
options3_case "assert.cpp 2" bugprone-assert-side-effect assert.cpp "-std=c++17" '{CheckOptions: {bugprone-assert-side-effect.CheckFunctionCalls: '"'"'true'"'"'}}' <<'XEOF'
10:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
11:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
12:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
9:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
XEOF
options3_case "assert.cpp 3" bugprone-assert-side-effect assert.cpp "-std=c++17" '{CheckOptions: {bugprone-assert-side-effect.IgnoredFunctions: '"'"'bump'"'"'}}' <<'XEOF'
10:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
9:3: side effect in assert() condition discarded in release builds [bugprone-assert-side-effect]
XEOF
cat > "$TMP/options3/constcast.cpp" <<'XEOF'




struct B { virtual ~B(); }; struct D : B {}; struct B2 {}; struct D2 : B2 {};
void f(const int* p, int* q, B* b, B2* b2) {
  int* a = const_cast<int*>(p);
  const int* c = const_cast<const int*>(q);
  D* d = static_cast<D*>(b);
  D2* e = static_cast<D2*>(b2);
}
XEOF
options3_case "constcast.cpp 0" cppcoreguidelines-pro-type-const-cast,cppcoreguidelines-pro-type-static-cast-downcast constcast.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:11: do not use static_cast to downcast from a base to a derived class [cppcoreguidelines-pro-type-static-cast-downcast]
7:12: do not use const_cast to remove const qualifier [cppcoreguidelines-pro-type-const-cast]
9:10: do not use static_cast to downcast from a base to a derived class; use dynamic_cast instead [cppcoreguidelines-pro-type-static-cast-downcast]
XEOF
options3_case "constcast.cpp 1" cppcoreguidelines-pro-type-const-cast,cppcoreguidelines-pro-type-static-cast-downcast constcast.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-pro-type-const-cast.StrictMode: '"'"'true'"'"'}}' <<'XEOF'
10:11: do not use static_cast to downcast from a base to a derived class [cppcoreguidelines-pro-type-static-cast-downcast]
7:12: do not use const_cast [cppcoreguidelines-pro-type-const-cast]
8:18: do not use const_cast [cppcoreguidelines-pro-type-const-cast]
9:10: do not use static_cast to downcast from a base to a derived class; use dynamic_cast instead [cppcoreguidelines-pro-type-static-cast-downcast]
XEOF
options3_case "constcast.cpp 2" cppcoreguidelines-pro-type-const-cast,cppcoreguidelines-pro-type-static-cast-downcast constcast.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-pro-type-static-cast-downcast.StrictMode: '"'"'false'"'"'}}' <<'XEOF'
7:12: do not use const_cast to remove const qualifier [cppcoreguidelines-pro-type-const-cast]
9:10: do not use static_cast to downcast from a base to a derived class; use dynamic_cast instead [cppcoreguidelines-pro-type-static-cast-downcast]
XEOF
cat > "$TMP/options3/emptyc.cpp" <<'XEOF'



namespace ns { struct E {}; } struct MyErr {}; struct Other {};
void g();
void f() {
  try { g(); } catch (const ns::E&) {}
  try { g(); } catch (MyErr) {}
  try { g(); } catch (Other) {
    // TODO later
  }
  try { g(); } catch (Other) {
    // @SKIP
  }
}
XEOF
options3_case "emptyc.cpp 0" bugprone-empty-catch emptyc.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
12:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
7:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
8:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
9:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
XEOF
options3_case "emptyc.cpp 1" bugprone-empty-catch emptyc.cpp "-std=c++17" '{CheckOptions: {bugprone-empty-catch.IgnoreCatchWithKeywords: '"'"'@SKIP'"'"'}}' <<'XEOF'
7:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
8:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
9:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
XEOF
options3_case "emptyc.cpp 2" bugprone-empty-catch emptyc.cpp "-std=c++17" '{CheckOptions: {bugprone-empty-catch.AllowEmptyCatchForExceptions: '"'"'ns::E;^My'"'"'}}' <<'XEOF'
12:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
9:16: empty catch statements hide issues; to handle exceptions appropriately, consider re-throwing, handling, or avoiding catch altogether [bugprone-empty-catch]
XEOF
cat > "$TMP/options3/forward.cpp" <<'XEOF'


#include <utility>
namespace my { template <class T> T&& fwd(T& t); }
template <class T> void sink(T&&);
template <class T> void f(T&& t) { sink(my::fwd<T>(t)); }
template <class T> void g(T&& t) { sink(std::forward<T>(t)); }
template <class T> void h(T&& t) {}
XEOF
options3_case "forward.cpp 0" cppcoreguidelines-missing-std-forward forward.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
6:31: forwarding reference parameter 't' is never forwarded inside the function body [cppcoreguidelines-missing-std-forward]
8:31: forwarding reference parameter 't' is never forwarded inside the function body [cppcoreguidelines-missing-std-forward]
XEOF
options3_case "forward.cpp 1" cppcoreguidelines-missing-std-forward forward.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-missing-std-forward.ForwardFunction: '"'"'::my::fwd'"'"'}}' <<'XEOF'
7:31: forwarding reference parameter 't' is never forwarded inside the function body [cppcoreguidelines-missing-std-forward]
8:31: forwarding reference parameter 't' is never forwarded inside the function body [cppcoreguidelines-missing-std-forward]
XEOF
cat > "$TMP/options3/implbool.cpp" <<'XEOF'



void take(bool); void takei(int);
void f(int a, bool b) {
  if (a && b) {}
  bool c = a || b;
  take(!a);
  takei(b && b);
  int d = b;
  take(a);
  unsigned u = false;
}
XEOF
options3_case "implbool.cpp 0" readability-implicit-bool-conversion implbool.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
11:8: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
12:16: implicit conversion 'bool' -> 'unsigned int' [readability-implicit-bool-conversion]
6:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
7:12: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
8:9: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
9:9: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
XEOF
options3_case "implbool.cpp 1" readability-implicit-bool-conversion implbool.cpp "-std=c++17" '{CheckOptions: {readability-implicit-bool-conversion.AllowLogicalOperatorConversion: '"'"'true'"'"'}}' <<'XEOF'
10:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
11:8: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
12:16: implicit conversion 'bool' -> 'unsigned int' [readability-implicit-bool-conversion]
6:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
7:12: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
8:9: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
9:9: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
XEOF
options3_case "implbool.cpp 2" readability-implicit-bool-conversion implbool.cpp "-std=c++17" '{CheckOptions: {readability-implicit-bool-conversion.UseUpperCaseLiteralSuffix: '"'"'true'"'"'}}' <<'XEOF'
10:11: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
11:8: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
12:16: implicit conversion 'bool' -> 'unsigned int' [readability-implicit-bool-conversion]
6:7: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
7:12: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
8:9: implicit conversion 'int' -> 'bool' [readability-implicit-bool-conversion]
9:9: implicit conversion 'bool' -> 'int' [readability-implicit-bool-conversion]
XEOF
cat > "$TMP/options3/lam.cpp" <<'XEOF'



#include <coroutine>
struct Task { struct promise_type { Task get_return_object(); std::suspend_never initial_suspend(); std::suspend_never final_suspend() noexcept; void return_void(); void unhandled_exception(); }; };
void f(int x) {
  auto a = [x]() -> Task { co_return; };
  auto b = [x](this auto) -> Task { co_return; };
}
XEOF
options3_case "lam.cpp 0" cppcoreguidelines-avoid-capturing-lambda-coroutines lam.cpp "-std=c++23" '{CheckOptions: {}}' <<'XEOF'
7:12: coroutine lambda may cause use-after-free, avoid captures or ensure lambda closure object has guaranteed lifetime [cppcoreguidelines-avoid-capturing-lambda-coroutines]
8:12: coroutine lambda may cause use-after-free, avoid captures or ensure lambda closure object has guaranteed lifetime [cppcoreguidelines-avoid-capturing-lambda-coroutines]
XEOF
options3_case "lam.cpp 1" cppcoreguidelines-avoid-capturing-lambda-coroutines lam.cpp "-std=c++23" '{CheckOptions: {cppcoreguidelines-avoid-capturing-lambda-coroutines.AllowExplicitObjectParameters: '"'"'true'"'"'}}' <<'XEOF'
7:12: coroutine lambda may cause use-after-free, avoid captures or ensure lambda closure object has guaranteed lifetime [cppcoreguidelines-avoid-capturing-lambda-coroutines]
XEOF
cat > "$TMP/options3/ptrarith.cpp" <<'XEOF'


void f(int* p) {
  p++; --p; p += 1; int x = p[2]; int* q = p + 1;
}
XEOF
options3_case "ptrarith.cpp 0" cppcoreguidelines-pro-bounds-pointer-arithmetic ptrarith.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
4:15: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
4:29: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
4:46: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
4:4: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
4:8: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
XEOF
options3_case "ptrarith.cpp 1" cppcoreguidelines-pro-bounds-pointer-arithmetic ptrarith.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-pro-bounds-pointer-arithmetic.AllowIncrementDecrementOperators: '"'"'true'"'"'}}' <<'XEOF'
4:15: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
4:29: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
4:46: do not use pointer arithmetic [cppcoreguidelines-pro-bounds-pointer-arithmetic]
XEOF
cat > "$TMP/options3/rvref.cpp" <<'XEOF'






#include <utility>
#include <string>
namespace my { template <class T> T&& yield(T& t); }
struct P { std::string a, b; };
void take(std::string);
void f(P&& p) { take(std::move(p.a)); }
void g(std::string&&) {}
template <class T> struct V { void h(T&& t) {} void i(std::string&& s) {} };
void j(std::string&& s) { take(my::yield(s)); }
void k(std::string&& s) { take(std::move(s)); }
std::string l(std::string&& s) { return s; }
XEOF
options3_case "rvref.cpp 0" cppcoreguidelines-rvalue-reference-param-not-moved rvref.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
12:12: rvalue reference parameter 'p' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
13:21: rvalue reference parameter '' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:42: rvalue reference parameter 't' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:69: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
15:22: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
17:29: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
XEOF
options3_case "rvref.cpp 1" cppcoreguidelines-rvalue-reference-param-not-moved rvref.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-rvalue-reference-param-not-moved.AllowPartialMove: '"'"'true'"'"'}}' <<'XEOF'
13:21: rvalue reference parameter '' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:42: rvalue reference parameter 't' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:69: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
15:22: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
17:29: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
XEOF
options3_case "rvref.cpp 2" cppcoreguidelines-rvalue-reference-param-not-moved rvref.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-rvalue-reference-param-not-moved.IgnoreUnnamedParams: '"'"'true'"'"'}}' <<'XEOF'
12:12: rvalue reference parameter 'p' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:42: rvalue reference parameter 't' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:69: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
15:22: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
17:29: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
XEOF
options3_case "rvref.cpp 3" cppcoreguidelines-rvalue-reference-param-not-moved rvref.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-rvalue-reference-param-not-moved.IgnoreNonDeducedTemplateTypes: '"'"'true'"'"'}}' <<'XEOF'
12:12: rvalue reference parameter 'p' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
13:21: rvalue reference parameter '' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:69: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
15:22: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
17:29: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
XEOF
options3_case "rvref.cpp 4" cppcoreguidelines-rvalue-reference-param-not-moved rvref.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-rvalue-reference-param-not-moved.MoveFunction: '"'"'::my::yield'"'"'}}' <<'XEOF'
12:12: rvalue reference parameter 'p' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
13:21: rvalue reference parameter '' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:42: rvalue reference parameter 't' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:69: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
16:22: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
17:29: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
XEOF
options3_case "rvref.cpp 5" cppcoreguidelines-rvalue-reference-param-not-moved rvref.cpp "-std=c++17" '{CheckOptions: {cppcoreguidelines-rvalue-reference-param-not-moved.AllowImplicitMove: '"'"'true'"'"'}}' <<'XEOF'
12:12: rvalue reference parameter 'p' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
13:21: rvalue reference parameter '' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:42: rvalue reference parameter 't' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
14:69: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
15:22: rvalue reference parameter 's' is never moved from inside the function body [cppcoreguidelines-rvalue-reference-param-not-moved]
XEOF
cat > "$TMP/options3/strcmpx.cpp" <<'XEOF'




#include <cstring>
int my_cmp(const char*, const char*);
void f(const char* a) {
  if (strcmp(a, "x")) {}
  if (!strcmp(a, "x")) {}
  if (strcmp(a, "x") == 1) {}
  if (my_cmp(a, "x")) {}
  if (strcmp(a, "x") != 0) {}
}
XEOF
options3_case "strcmpx.cpp 0" bugprone-suspicious-string-compare strcmpx.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
10:7: function 'strcmp' is compared to a suspicious constant [bugprone-suspicious-string-compare]
8:7: function 'strcmp' is called without explicitly comparing result [bugprone-suspicious-string-compare]
XEOF
options3_case "strcmpx.cpp 1" bugprone-suspicious-string-compare strcmpx.cpp "-std=c++17" '{CheckOptions: {bugprone-suspicious-string-compare.WarnOnImplicitComparison: '"'"'false'"'"'}}' <<'XEOF'
10:7: function 'strcmp' is compared to a suspicious constant [bugprone-suspicious-string-compare]
XEOF
options3_case "strcmpx.cpp 2" bugprone-suspicious-string-compare strcmpx.cpp "-std=c++17" '{CheckOptions: {bugprone-suspicious-string-compare.WarnOnLogicalNotComparison: '"'"'true'"'"'}}' <<'XEOF'
10:7: function 'strcmp' is compared to a suspicious constant [bugprone-suspicious-string-compare]
8:7: function 'strcmp' is called without explicitly comparing result [bugprone-suspicious-string-compare]
9:8: function 'strcmp' is compared using logical not operator [bugprone-suspicious-string-compare]
XEOF
options3_case "strcmpx.cpp 3" bugprone-suspicious-string-compare strcmpx.cpp "-std=c++17" '{CheckOptions: {bugprone-suspicious-string-compare.StringCompareLikeFunctions: '"'"'my_cmp'"'"'}}' <<'XEOF'
10:7: function 'strcmp' is compared to a suspicious constant [bugprone-suspicious-string-compare]
11:7: function 'my_cmp' is called without explicitly comparing result [bugprone-suspicious-string-compare]
8:7: function 'strcmp' is called without explicitly comparing result [bugprone-suspicious-string-compare]
XEOF
cat > "$TMP/options3/comma.cpp" <<'XEOF'




const char* a[] = {"a", "b", "c", "d", "e" "f", "g", "h"};
const char* b[] = {"a", "b" "c", "d"};
const char* c[] = {"a", "b", "c", "d", "e", "f" "g" "x", "h"};
XEOF
options3_case "comma.cpp 0" bugprone-suspicious-missing-comma comma.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
5:40: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
7:45: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
XEOF
options3_case "comma.cpp 1" bugprone-suspicious-missing-comma comma.cpp "-std=c++17" '{CheckOptions: {bugprone-suspicious-missing-comma.SizeThreshold: '"'"'2'"'"'}}' <<'XEOF'
5:40: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
7:45: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
XEOF
options3_case "comma.cpp 2" bugprone-suspicious-missing-comma comma.cpp "-std=c++17" '{CheckOptions: {bugprone-suspicious-missing-comma.RatioThreshold: '"'"'.9'"'"'}}' <<'XEOF'
5:40: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
7:45: suspicious string literal, probably missing a comma [bugprone-suspicious-missing-comma]
XEOF
options3_case "comma.cpp 3" bugprone-suspicious-missing-comma comma.cpp "-std=c++17" '{CheckOptions: {bugprone-suspicious-missing-comma.MaxConcatenatedTokens: '"'"'2'"'"'}}' <<'XEOF'
XEOF
cat > "$TMP/options3/deldup.cpp" <<'XEOF'


#include <vector>
#include <vector>
#include <string>
#include <string>
XEOF
options3_case "deldup.cpp 0" readability-duplicate-include deldup.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
4:1: duplicate include [readability-duplicate-include]
6:1: duplicate include [readability-duplicate-include]
XEOF
options3_case "deldup.cpp 1" readability-duplicate-include deldup.cpp "-std=c++17" '{CheckOptions: {readability-duplicate-include.IgnoredFilesList: '"'"'vector;x.*'"'"'}}' <<'XEOF'
6:1: duplicate include [readability-duplicate-include]
XEOF
cat > "$TMP/options3/enumu.cpp" <<'XEOF'


enum A { a = 1, b = 2, c = 4 };
enum B { d = 1, e = 3, f = 5 };
void g() { int x = a | d; int y = b | e; int z = c + f; }
XEOF
options3_case "enumu.cpp 0" bugprone-suspicious-enum-usage enumu.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
5:22: enum values are from different enum types [bugprone-suspicious-enum-usage]
5:37: enum values are from different enum types [bugprone-suspicious-enum-usage]
XEOF
options3_case "enumu.cpp 1" bugprone-suspicious-enum-usage enumu.cpp "-std=c++17" '{CheckOptions: {bugprone-suspicious-enum-usage.StrictMode: '"'"'true'"'"'}}' <<'XEOF'
5:22: enum values are from different enum types [bugprone-suspicious-enum-usage]
5:37: enum values are from different enum types [bugprone-suspicious-enum-usage]
XEOF
cat > "$TMP/options3/err33.cpp" <<'XEOF'






#include <cstdio>
namespace my { struct Err {}; Err h(); int g(); }
void f() {
  my::h();
  my::g();
  (void)my::h();
  fopen("a", "r");
}
XEOF
options3_case "err33.cpp 0" cert-err33-c,bugprone-unused-return-value err33.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
13:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
XEOF
options3_case "err33.cpp 1" cert-err33-c,bugprone-unused-return-value err33.cpp "-std=c++17" '{CheckOptions: {cert-err33-c.CheckedReturnTypes: '"'"'^::my::Err$'"'"'}}' <<'XEOF'
10:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
13:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
XEOF
options3_case "err33.cpp 2" cert-err33-c,bugprone-unused-return-value err33.cpp "-std=c++17" '{CheckOptions: {bugprone-unused-return-value.CheckedReturnTypes: '"'"'^::my::Err$'"'"'}}' <<'XEOF'
10:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
12:9: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
13:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
XEOF
options3_case "err33.cpp 3" cert-err33-c,bugprone-unused-return-value err33.cpp "-std=c++17" '{CheckOptions: {bugprone-unused-return-value.CheckedFunctions: '"'"'::my::g'"'"'}}' <<'XEOF'
11:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [bugprone-unused-return-value]
13:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
XEOF
options3_case "err33.cpp 4" cert-err33-c,bugprone-unused-return-value err33.cpp "-std=c++17" '{CheckOptions: {bugprone-unused-return-value.AllowCastToVoid: '"'"'true'"'"'}}' <<'XEOF'
13:3: the value returned by this function should not be disregarded; neglecting it may lead to errors [cert-err33-c]
XEOF
cat > "$TMP/options3/members.cpp" <<'XEOF'


struct B { B(); B(const B&); };
struct S : B { S(const S&) : B() {} S() : B() {} };
XEOF
options3_case "members.cpp 0" readability-redundant-member-init members.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
4:30: initializer for base class 'B' is redundant [readability-redundant-member-init]
4:43: initializer for base class 'B' is redundant [readability-redundant-member-init]
XEOF
options3_case "members.cpp 1" readability-redundant-member-init members.cpp "-std=c++17" '{CheckOptions: {readability-redundant-member-init.IgnoreBaseInCopyConstructors: '"'"'true'"'"'}}' <<'XEOF'
4:43: initializer for base class 'B' is redundant [readability-redundant-member-init]
XEOF
cat > "$TMP/options3/nodisc.cpp" <<'XEOF'


struct S { int get() const; bool empty() const; };
XEOF
options3_case "nodisc.cpp 0" modernize-use-nodiscard nodisc.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
3:12: function 'get' should be marked [[nodiscard]] [modernize-use-nodiscard]
3:29: function 'empty' should be marked [[nodiscard]] [modernize-use-nodiscard]
XEOF
options3_case "nodisc.cpp 1" modernize-use-nodiscard nodisc.cpp "-std=c++17" '{CheckOptions: {modernize-use-nodiscard.ReplacementString: '"'"'NO_DISCARD'"'"'}}' <<'XEOF'
3:12: function 'get' should be marked NO_DISCARD [modernize-use-nodiscard]
3:29: function 'empty' should be marked NO_DISCARD [modernize-use-nodiscard]
XEOF
cat > "$TMP/options3/noex.cpp" <<'XEOF'




void f() throw();
void g() throw(int);
struct S { ~S() throw(int); };
XEOF
options3_case "noex.cpp 0" modernize-use-noexcept noex.cpp "-std=c++14" '{CheckOptions: {}}' <<'XEOF'
5:10: dynamic exception specification 'throw()' is deprecated; consider using 'noexcept' instead [modernize-use-noexcept]
6:10: dynamic exception specification 'throw(int)' is deprecated; consider using 'noexcept(false)' instead [modernize-use-noexcept]
7:17: dynamic exception specification 'throw(int)' is deprecated; consider using 'noexcept(false)' instead [modernize-use-noexcept]
XEOF
options3_case "noex.cpp 1" modernize-use-noexcept noex.cpp "-std=c++14" '{CheckOptions: {modernize-use-noexcept.ReplacementString: '"'"'NOEXCEPT'"'"'}}' <<'XEOF'
5:10: dynamic exception specification 'throw()' is deprecated; consider using 'NOEXCEPT' instead [modernize-use-noexcept]
6:10: dynamic exception specification 'throw(int)' is deprecated; consider removing it instead [modernize-use-noexcept]
7:17: dynamic exception specification 'throw(int)' is deprecated; consider removing it instead [modernize-use-noexcept]
XEOF
options3_case "noex.cpp 2" modernize-use-noexcept noex.cpp "-std=c++14" '{CheckOptions: {modernize-use-noexcept.UseNoexceptFalse: '"'"'false'"'"'}}' <<'XEOF'
5:10: dynamic exception specification 'throw()' is deprecated; consider using 'noexcept' instead [modernize-use-noexcept]
6:10: dynamic exception specification 'throw(int)' is deprecated; consider removing it instead [modernize-use-noexcept]
7:17: dynamic exception specification 'throw(int)' is deprecated; consider using 'noexcept(false)' instead [modernize-use-noexcept]
XEOF
cat > "$TMP/options3/parens.cpp" <<'XEOF'


int keep, other;
void f() { int a = (keep); int b = (other); }
XEOF
options3_case "parens.cpp 0" readability-redundant-parentheses parens.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
4:20: redundant parentheses around expression [readability-redundant-parentheses]
4:36: redundant parentheses around expression [readability-redundant-parentheses]
XEOF
options3_case "parens.cpp 1" readability-redundant-parentheses parens.cpp "-std=c++17" '{CheckOptions: {readability-redundant-parentheses.AllowedDecls: '"'"'std::max;keep'"'"'}}' <<'XEOF'
4:36: redundant parentheses around expression [readability-redundant-parentheses]
XEOF
cat > "$TMP/options3/paths.cpp" <<'XEOF'


enum E { A, B, C };
void f(int x, E e) {
  if (x == 1) {} else if (x == 2) {}
  switch (x) { case 1: break; case 2: break; }
  switch (e) { case A: break; case B: break; }
}
XEOF
options3_case "paths.cpp 0" bugprone-unhandled-code-paths paths.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
6:3: potential uncovered code path; add a default label [bugprone-unhandled-code-paths]
XEOF
options3_case "paths.cpp 1" bugprone-unhandled-code-paths paths.cpp "-std=c++17" '{CheckOptions: {bugprone-unhandled-code-paths.WarnOnMissingElse: '"'"'true'"'"'}}' <<'XEOF'
5:23: potentially uncovered codepath; add an ending else statement [bugprone-unhandled-code-paths]
6:3: potential uncovered code path; add a default label [bugprone-unhandled-code-paths]
XEOF
cat > "$TMP/options3/retvoid.cpp" <<'XEOF'


void g();

void f(int x) { if (x) return g(); }
void h(int x) { if (x) { return g(); } return g(); }
XEOF
options3_case "retvoid.cpp 0" readability-avoid-return-with-void-value retvoid.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
5:24: return statement within a void function should not have a specified return value [readability-avoid-return-with-void-value]
6:26: return statement within a void function should not have a specified return value [readability-avoid-return-with-void-value]
6:40: return statement within a void function should not have a specified return value [readability-avoid-return-with-void-value]
XEOF
options3_case "retvoid.cpp 1" readability-avoid-return-with-void-value retvoid.cpp "-std=c++17" '{CheckOptions: {readability-avoid-return-with-void-value.StrictMode: '"'"'false'"'"'}}' <<'XEOF'
6:26: return statement within a void function should not have a specified return value [readability-avoid-return-with-void-value]
6:40: return statement within a void function should not have a specified return value [readability-avoid-return-with-void-value]
XEOF
cat > "$TMP/options3/strctor.cpp" <<'XEOF'




#include <string>
namespace my { struct Str { Str(int, char); }; }
void f() {
  std::string a(0, 'x');
  std::string b('x', 50);
  std::string c(100, 'x');
  std::string d(0x1000000, 'x');
  my::Str e(0, 'x');
}
XEOF
options3_case "strctor.cpp 0" bugprone-string-constructor strctor.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
11:15: suspicious large length parameter [bugprone-string-constructor]
8:15: constructor creating an empty string [bugprone-string-constructor]
9:15: string constructor parameters are probably swapped; expecting string(count, character) [bugprone-string-constructor]
XEOF
options3_case "strctor.cpp 1" bugprone-string-constructor strctor.cpp "-std=c++17" '{CheckOptions: {bugprone-string-constructor.WarnOnLargeLength: '"'"'false'"'"'}}' <<'XEOF'
8:15: constructor creating an empty string [bugprone-string-constructor]
9:15: string constructor parameters are probably swapped; expecting string(count, character) [bugprone-string-constructor]
XEOF
options3_case "strctor.cpp 2" bugprone-string-constructor strctor.cpp "-std=c++17" '{CheckOptions: {bugprone-string-constructor.LargeLengthThreshold: '"'"'10'"'"'}}' <<'XEOF'
10:15: suspicious large length parameter [bugprone-string-constructor]
11:15: suspicious large length parameter [bugprone-string-constructor]
8:15: constructor creating an empty string [bugprone-string-constructor]
9:15: string constructor parameters are probably swapped; expecting string(count, character) [bugprone-string-constructor]
XEOF
options3_case "strctor.cpp 3" bugprone-string-constructor strctor.cpp "-std=c++17" '{CheckOptions: {bugprone-string-constructor.StringNames: '"'"'::std::basic_string;::my::Str'"'"'}}' <<'XEOF'
11:15: suspicious large length parameter [bugprone-string-constructor]
8:15: constructor creating an empty string [bugprone-string-constructor]
9:15: string constructor parameters are probably swapped; expecting string(count, character) [bugprone-string-constructor]
XEOF
cat > "$TMP/options3/tagged.cpp" <<'XEOF'





enum E1 { a1, b1, c1 };
enum E2 { a2, b2, count };
enum E3 { a3, b3, num_e };
struct S1 { E1 k; union { int i; float f; } u; };
struct S2 { E2 k; union { int i; float f; } u; };
struct S3 { E3 k; union { int i; float f; } u; };
XEOF
options3_case "tagged.cpp 0" bugprone-tagged-union-member-count tagged.cpp "-std=c++17" '{CheckOptions: {}}' <<'XEOF'
XEOF
options3_case "tagged.cpp 1" bugprone-tagged-union-member-count tagged.cpp "-std=c++17" '{CheckOptions: {bugprone-tagged-union-member-count.StrictMode: '"'"'true'"'"'}}' <<'XEOF'
11:8: tagged union has fewer data members (2) than tags (3)! [bugprone-tagged-union-member-count]
9:8: tagged union has fewer data members (2) than tags (3)! [bugprone-tagged-union-member-count]
XEOF
options3_case "tagged.cpp 2" bugprone-tagged-union-member-count tagged.cpp "-std=c++17" '{CheckOptions: {bugprone-tagged-union-member-count.EnableCountingEnumHeuristic: '"'"'false'"'"'}}' <<'XEOF'
XEOF
options3_case "tagged.cpp 3" bugprone-tagged-union-member-count tagged.cpp "-std=c++17" '{CheckOptions: {bugprone-tagged-union-member-count.CountingEnumPrefixes: '"'"'num'"'"'}}' <<'XEOF'
XEOF
options3_case "tagged.cpp 4" bugprone-tagged-union-member-count tagged.cpp "-std=c++17" '{CheckOptions: {bugprone-tagged-union-member-count.CountingEnumSuffixes: '"'"'_end'"'"'}}' <<'XEOF'
XEOF
