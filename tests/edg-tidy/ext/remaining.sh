# remaining: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# Expected lines are clang-tidy 23's.

mkdir -p "$TMP/rem"

# rem_case LABEL FILE CONFIG STD: the warnings must equal those on stdin.
rem_case() {
  local label="$1" file="$2" cfg="$3" std="$4" got want
  got=$("$BIN" "--config-file=$cfg" "$file" -- "-std=$std" "-I$TMP/rem" 2>&1 | grep -E '(warning|error):' |
    sed 's|^[^:]*/||' | LC_ALL=C sort || true)
  want=$(LC_ALL=C sort)
  assert_eq "$label" "$got" "$want"
}


# readability-identifier-naming: every kind of declaration.
cat > "$TMP/rem/cfg" <<'REM_EOF'
Checks: '-*,readability-identifier-naming'
CheckOptions:
  readability-identifier-naming.NamespaceCase: lower_case
  readability-identifier-naming.InlineNamespaceCase: UPPER_CASE
  readability-identifier-naming.EnumConstantCase: UPPER_CASE
  readability-identifier-naming.ScopedEnumConstantCase: CamelCase
  readability-identifier-naming.ConstexprVariableCase: CamelCase
  readability-identifier-naming.PrivateMemberCase: lower_case
  readability-identifier-naming.ProtectedMemberCase: camelBack
  readability-identifier-naming.PublicMemberCase: lower_case
  readability-identifier-naming.ClassConstantCase: CamelCase
  readability-identifier-naming.ClassMemberCase: lower_case
  readability-identifier-naming.GlobalConstantCase: UPPER_CASE
  readability-identifier-naming.GlobalVariableCase: lower_case
  readability-identifier-naming.LocalConstantCase: camelBack
  readability-identifier-naming.LocalVariableCase: lower_case
  readability-identifier-naming.LocalPointerCase: camelBack
  readability-identifier-naming.StaticConstantCase: UPPER_CASE
  readability-identifier-naming.StaticVariableCase: lower_case
  readability-identifier-naming.ParameterCase: lower_case
  readability-identifier-naming.PointerParameterCase: camelBack
  readability-identifier-naming.ConstantParameterCase: CamelCase
  readability-identifier-naming.ParameterPackCase: CamelCase
  readability-identifier-naming.AbstractClassCase: Camel_Snake_Case
  readability-identifier-naming.StructCase: CamelCase
  readability-identifier-naming.ClassCase: CamelCase
  readability-identifier-naming.UnionCase: CamelCase
  readability-identifier-naming.EnumCase: CamelCase
  readability-identifier-naming.GlobalFunctionCase: CamelCase
  readability-identifier-naming.FunctionCase: camelBack
  readability-identifier-naming.ConstexprFunctionCase: UPPER_CASE
  readability-identifier-naming.ClassMethodCase: CamelCase
  readability-identifier-naming.VirtualMethodCase: camel_Snake_Back
  readability-identifier-naming.PrivateMethodCase: camelBack
  readability-identifier-naming.PublicMethodCase: camelBack
  readability-identifier-naming.TypeTemplateParameterCase: CamelCase
  readability-identifier-naming.ValueTemplateParameterCase: UPPER_CASE
  readability-identifier-naming.TemplateTemplateParameterCase: CamelCase
  readability-identifier-naming.TypeAliasCase: CamelCase
  readability-identifier-naming.TypedefCase: lower_case
  readability-identifier-naming.MacroDefinitionCase: UPPER_CASE
  readability-identifier-naming.ConceptCase: CamelCase
  readability-identifier-naming.PrivateMemberSuffix: _
  readability-identifier-naming.TypedefSuffix: _t
  readability-identifier-naming.GlobalVariablePrefix: g_
REM_EOF
cat > "$TMP/rem/c2" <<'REM_EOF'
Checks: '-*,readability-identifier-naming'
CheckOptions:
  readability-identifier-naming.VariableCase: lower_case
  readability-identifier-naming.GlobalVariableCase: camelBack
  readability-identifier-naming.GlobalVariablePrefix: k
  readability-identifier-naming.LocalVariableIgnoredRegexp: 'ignored_.*'
  readability-identifier-naming.MacroDefinitionCase: camelBack
REM_EOF
cat > "$TMP/rem/n.cc" <<'REM_EOF'
#define my_Macro 1
#define OK_MACRO(x) (x)
namespace BadNs { int x_1; }
inline namespace inl_ns { }
enum Color_e { red_one, Green };
enum class scoped_e { bad_one, Good };
struct bad_struct { int Public_Field; static int BadStatic; static const int bad_const = 1; };
class Foo {
public:
  Foo() : X(0) {}
  virtual void DoVirtual(int Arg) {}
  static void do_static();
  void Public_Method() const;
  int Pub;
protected:
  int Prot_field;
private:
  int X;
  const int Y = 2;
  int good_;
  void Private_M() {}
};
void Foo::Public_Method() const { int Local_Var = 0; const int Local_Const = 1; static int Static_Var; static const int static_c = 1; int* Local_Ptr = nullptr; (void)Local_Var; }
struct Abstract_ok { virtual void f() = 0; };
struct abstract_bad { virtual void g() = 0; };
union my_union { int a; float B; };
int GlobalVar = 0;
int g_ok = 1;
const int globalConst = 3;
constexpr int bad_constexpr = 3;
int* GlobalPtr;
typedef int BadTypedef;
using bad_alias = int;
template <typename t_param, int n_val> struct tmpl_s { t_param Member_1; };
template <template <class> class tt, class... rest> void TFunc(rest... Args) { int In_Template = 0; }
constexpr int bad_cf() { return 1; }
static void Static_func(int Param_A, const int param_b, int* Ptr_c, const char *const cp);
void proto_func(int Proto_Param, int, const Foo &Ref_param = Foo(), void (*Fn_Ptr)(int) = 0);
void proto_func(int Def_Param, int, const Foo &, void (*)(int)) {}
int main(int argc, char** argv) { for (int I = 0; I < 1; ++I) {} try {} catch (int Ex) {} auto lam = [Cap = 1](int Lam_P) { return Cap; }; return 0; }
template <class T> concept bad_concept = true;
namespace { void Anon_fn() {} int anon_var; }
extern int ext_Var;
int ext_Var = 0;
struct Derived : Foo { void DoVirtual(int Arg) override {} void Public_Method(); };
REM_EOF
rem_case "identifier naming kinds" "$TMP/rem/n.cc" "$TMP/rem/cfg" c++20 <<'REM_EOF'
n.cc:11:16: warning: invalid case style for virtual method 'DoVirtual' [readability-identifier-naming]
n.cc:11:30: warning: invalid case style for parameter 'Arg' [readability-identifier-naming]
n.cc:12:15: warning: invalid case style for class method 'do_static' [readability-identifier-naming]
n.cc:13:8: warning: invalid case style for public method 'Public_Method' [readability-identifier-naming]
n.cc:14:7: warning: invalid case style for public member 'Pub' [readability-identifier-naming]
n.cc:16:7: warning: invalid case style for protected member 'Prot_field' [readability-identifier-naming]
n.cc:18:7: warning: invalid case style for private member 'X' [readability-identifier-naming]
n.cc:19:13: warning: invalid case style for private member 'Y' [readability-identifier-naming]
n.cc:1:9: warning: invalid case style for macro definition 'my_Macro' [readability-identifier-naming]
n.cc:21:8: warning: invalid case style for private method 'Private_M' [readability-identifier-naming]
n.cc:23:121: warning: invalid case style for static constant 'static_c' [readability-identifier-naming]
n.cc:23:140: warning: invalid case style for local pointer 'Local_Ptr' [readability-identifier-naming]
n.cc:23:39: warning: invalid case style for local variable 'Local_Var' [readability-identifier-naming]
n.cc:23:64: warning: invalid case style for local constant 'Local_Const' [readability-identifier-naming]
n.cc:23:92: warning: invalid case style for static variable 'Static_Var' [readability-identifier-naming]
n.cc:24:8: warning: invalid case style for abstract class 'Abstract_ok' [readability-identifier-naming]
n.cc:25:8: warning: invalid case style for abstract class 'abstract_bad' [readability-identifier-naming]
n.cc:26:31: warning: invalid case style for public member 'B' [readability-identifier-naming]
n.cc:26:7: warning: invalid case style for union 'my_union' [readability-identifier-naming]
n.cc:27:5: warning: invalid case style for global variable 'GlobalVar' [readability-identifier-naming]
n.cc:29:11: warning: invalid case style for global constant 'globalConst' [readability-identifier-naming]
n.cc:30:15: warning: invalid case style for constexpr variable 'bad_constexpr' [readability-identifier-naming]
n.cc:31:6: warning: invalid case style for global variable 'GlobalPtr' [readability-identifier-naming]
n.cc:32:13: warning: invalid case style for typedef 'BadTypedef' [readability-identifier-naming]
n.cc:33:7: warning: invalid case style for type alias 'bad_alias' [readability-identifier-naming]
n.cc:34:20: warning: invalid case style for type template parameter 't_param' [readability-identifier-naming]
n.cc:34:33: warning: invalid case style for value template parameter 'n_val' [readability-identifier-naming]
n.cc:34:47: warning: invalid case style for struct 'tmpl_s' [readability-identifier-naming]
n.cc:34:64: warning: invalid case style for public member 'Member_1' [readability-identifier-naming]
n.cc:35:34: warning: invalid case style for template template parameter 'tt' [readability-identifier-naming]
n.cc:35:47: warning: invalid case style for type template parameter 'rest' [readability-identifier-naming]
n.cc:35:84: warning: invalid case style for local variable 'In_Template' [readability-identifier-naming]
n.cc:36:15: warning: invalid case style for constexpr function 'bad_cf' [readability-identifier-naming]
n.cc:37:13: warning: invalid case style for function 'Static_func' [readability-identifier-naming]
n.cc:37:29: warning: invalid case style for parameter 'Param_A' [readability-identifier-naming]
n.cc:37:48: warning: invalid case style for constant parameter 'param_b' [readability-identifier-naming]
n.cc:37:62: warning: invalid case style for pointer parameter 'Ptr_c' [readability-identifier-naming]
n.cc:37:87: warning: invalid case style for constant parameter 'cp' [readability-identifier-naming]
n.cc:38:21: warning: invalid case style for parameter 'Proto_Param' [readability-identifier-naming]
n.cc:38:50: warning: invalid case style for parameter 'Ref_param' [readability-identifier-naming]
n.cc:38:6: warning: invalid case style for global function 'proto_func' [readability-identifier-naming]
n.cc:38:76: warning: invalid case style for pointer parameter 'Fn_Ptr' [readability-identifier-naming]
n.cc:39:21: warning: invalid case style for parameter 'Def_Param' [readability-identifier-naming]
n.cc:3:11: warning: invalid case style for namespace 'BadNs' [readability-identifier-naming]
n.cc:3:23: warning: invalid case style for global variable 'x_1' [readability-identifier-naming]
n.cc:40:103: warning: invalid case style for local variable 'Cap' [readability-identifier-naming]
n.cc:40:116: warning: invalid case style for parameter 'Lam_P' [readability-identifier-naming]
n.cc:40:44: warning: invalid case style for local variable 'I' [readability-identifier-naming]
n.cc:40:84: warning: invalid case style for local variable 'Ex' [readability-identifier-naming]
n.cc:41:28: warning: invalid case style for concept 'bad_concept' [readability-identifier-naming]
n.cc:42:18: warning: invalid case style for function 'Anon_fn' [readability-identifier-naming]
n.cc:42:35: warning: invalid case style for global variable 'anon_var' [readability-identifier-naming]
n.cc:43:12: warning: invalid case style for global variable 'ext_Var' [readability-identifier-naming]
n.cc:45:43: warning: invalid case style for parameter 'Arg' [readability-identifier-naming]
n.cc:4:18: warning: invalid case style for inline namespace 'inl_ns' [readability-identifier-naming]
n.cc:5:16: warning: invalid case style for enum constant 'red_one' [readability-identifier-naming]
n.cc:5:25: warning: invalid case style for enum constant 'Green' [readability-identifier-naming]
n.cc:5:6: warning: invalid case style for enum 'Color_e' [readability-identifier-naming]
n.cc:6:12: warning: invalid case style for enum 'scoped_e' [readability-identifier-naming]
n.cc:6:23: warning: invalid case style for scoped enum constant 'bad_one' [readability-identifier-naming]
n.cc:7:25: warning: invalid case style for public member 'Public_Field' [readability-identifier-naming]
n.cc:7:50: warning: invalid case style for class member 'BadStatic' [readability-identifier-naming]
n.cc:7:78: warning: invalid case style for class constant 'bad_const' [readability-identifier-naming]
n.cc:7:8: warning: invalid case style for struct 'bad_struct' [readability-identifier-naming]
REM_EOF
cat > "$TMP/rem/l.cc" <<'REM_EOF'
void g(int); int f() { int Aa = 0; auto lam = [Cap = 1, &Aa, Bb{2}](int Qq) { return Cap + Aa; }; g([Other = 2]{ return 1; }()); return lam(1); }
REM_EOF
rem_case "identifier naming lambdas" "$TMP/rem/l.cc" "$TMP/rem/cfg" c++20 <<'REM_EOF'
l.cc:1:102: warning: invalid case style for local variable 'Other' [readability-identifier-naming]
l.cc:1:18: warning: invalid case style for global function 'f' [readability-identifier-naming]
l.cc:1:28: warning: invalid case style for local variable 'Aa' [readability-identifier-naming]
l.cc:1:48: warning: invalid case style for local variable 'Cap' [readability-identifier-naming]
l.cc:1:62: warning: invalid case style for local variable 'Bb' [readability-identifier-naming]
l.cc:1:6: warning: invalid case style for global function 'g' [readability-identifier-naming]
l.cc:1:73: warning: invalid case style for parameter 'Qq' [readability-identifier-naming]
REM_EOF
cat > "$TMP/rem/k.cc" <<'REM_EOF'
struct e_mpty {}; class c_c;
void Fn_a(int Arg_one, const char *, unsigned long);
REM_EOF
rem_case "identifier naming unnamed parameters and undefined class" "$TMP/rem/k.cc" "$TMP/rem/cfg" c++20 <<'REM_EOF'
k.cc:1:8: warning: invalid case style for struct 'e_mpty' [readability-identifier-naming]
k.cc:2:15: warning: invalid case style for parameter 'Arg_one' [readability-identifier-naming]
k.cc:2:6: warning: invalid case style for global function 'Fn_a' [readability-identifier-naming]
REM_EOF
cat > "$TMP/rem/p.cc" <<'REM_EOF'
int Int = 0; int Return_ = 0; int xInt_ = 0; int kFoo = 0; int k_bad_one = 0; int __reserved_x = 0; int A1B2c = 0; int HTTPServer_v2 = 0; int NEW = 0; int Delete = 0;
#define lower_mac 1
void f() { int ignored_Name = 0; int X = 1; }
REM_EOF
rem_case "identifier naming prefix, ignored names, unsplittable" "$TMP/rem/p.cc" "$TMP/rem/c2" c++17 <<'REM_EOF'
p.cc:1:105: warning: invalid case style for global variable 'A1B2c' [readability-identifier-naming]
p.cc:1:120: warning: invalid case style for global variable 'HTTPServer_v2' [readability-identifier-naming]
p.cc:1:143: warning: invalid case style for global variable 'NEW' [readability-identifier-naming]
p.cc:1:156: warning: invalid case style for global variable 'Delete' [readability-identifier-naming]
p.cc:1:18: warning: invalid case style for global variable 'Return_' [readability-identifier-naming]
p.cc:1:35: warning: invalid case style for global variable 'xInt_' [readability-identifier-naming]
p.cc:1:50: warning: invalid case style for global variable 'kFoo' [readability-identifier-naming]
p.cc:1:5: warning: invalid case style for global variable 'Int' [readability-identifier-naming]
p.cc:1:64: warning: invalid case style for global variable 'k_bad_one' [readability-identifier-naming]
p.cc:1:83: warning: invalid case style for global variable '__reserved_x' [readability-identifier-naming]
p.cc:2:9: warning: invalid case style for macro definition 'lower_mac' [readability-identifier-naming]
REM_EOF


# the other checks
cat > "$TMP/rem/cf_c" <<'REM_EOF'
Checks: '-*,misc-confusable-identifiers'
REM_EOF
cat > "$TMP/rem/c.cc" <<'REM_EOF'
int l1; int ll; int I0; int lO; int rn_x; int m_x;
int foo; int fоo;
void f(int rn, int m) { int O0 = 0; int OO = 1; }
struct S { int l; int I; void g() { int Il = 0; int ll = 1; } };
namespace N1 { int ab1; }
namespace N2 { int abl; }
int abl2; int ab12;
REM_EOF
rem_case "confusable identifiers" "$TMP/rem/c.cc" "$TMP/rem/cf_c" c++17 <<'REM_EOF'
c.cc:1:13: warning: 'll' is confusable with 'l1' [misc-confusable-identifiers]
c.cc:1:29: warning: 'lO' is confusable with 'I0' [misc-confusable-identifiers]
c.cc:1:47: warning: 'm_x' is confusable with 'rn_x' [misc-confusable-identifiers]
c.cc:2:14: warning: 'fоo' is confusable with 'foo' [misc-confusable-identifiers]
c.cc:3:20: warning: 'm' is confusable with 'rn' [misc-confusable-identifiers]
c.cc:3:41: warning: 'OO' is confusable with 'O0' [misc-confusable-identifiers]
c.cc:4:23: warning: 'I' is confusable with 'l' [misc-confusable-identifiers]
c.cc:4:41: warning: 'Il' is confusable with 'l1' [misc-confusable-identifiers]
c.cc:4:41: warning: 'Il' is confusable with 'll' [misc-confusable-identifiers]
c.cc:4:53: warning: 'll' is confusable with 'Il' [misc-confusable-identifiers]
c.cc:7:15: warning: 'ab12' is confusable with 'abl2' [misc-confusable-identifiers]
REM_EOF
cat > "$TMP/rem/cf_o" <<'REM_EOF'
Checks: '-*,bugprone-default-operator-new-on-overaligned-type'
REM_EOF
cat > "$TMP/rem/o.cc" <<'REM_EOF'
struct alignas(128) V { int x; };
struct alignas(128) W { void *operator new(decltype(sizeof 0)); void *operator new[](decltype(sizeof 0)); int x; };
void f() { new V; new V[4]; new W; new W[2]; V v; new int; }
REM_EOF
rem_case "over-aligned new" "$TMP/rem/o.cc" "$TMP/rem/cf_o" c++14 <<'REM_EOF'
o.cc:3:12: warning: allocation function returns a pointer with alignment 16 but the over-aligned type being allocated requires alignment 128 [bugprone-default-operator-new-on-overaligned-type]
o.cc:3:19: warning: allocation function returns a pointer with alignment 16 but the over-aligned type being allocated requires alignment 128 [bugprone-default-operator-new-on-overaligned-type]
REM_EOF
cat > "$TMP/rem/cf_o2" <<'REM_EOF'
Checks: '-*,cert-mem57-cpp'
REM_EOF
rem_case "over-aligned new, alias" "$TMP/rem/o.cc" "$TMP/rem/cf_o2" c++11 <<'REM_EOF'
o.cc:3:12: warning: allocation function returns a pointer with alignment 16 but the over-aligned type being allocated requires alignment 128 [cert-mem57-cpp]
o.cc:3:19: warning: allocation function returns a pointer with alignment 16 but the over-aligned type being allocated requires alignment 128 [cert-mem57-cpp]
REM_EOF
rem_case "over-aligned new in C++17" "$TMP/rem/o.cc" "$TMP/rem/cf_o" c++17 <<'REM_EOF'
REM_EOF
cat > "$TMP/rem/cf_r" <<'REM_EOF'
Checks: '-*,bugprone-raw-memory-call-on-non-trivial-type'
REM_EOF
cat > "$TMP/rem/r2.cc" <<'REM_EOF'
extern "C" { void *memcpy(void*,const void*,decltype(sizeof 0)); int memcmp(const void*,const void*,decltype(sizeof 0)); void *memset(void*,int,decltype(sizeof 0)); }
struct A { int a; private: int b; public: A(); };
struct B : A { int c; };
struct C { virtual ~C(); };
struct D { int x; D(const D&) = default; D(); };
struct E { int x = 0; };
struct F { F() = default; int &r; };
struct G { G &operator=(const G&); };
union U { int a; float f; };
struct H { H(H&&); H(); };
void h() {
  A a, a2; B b, b2; C c, c2; D d, d2; E e, e2; G g, g2; U u; H hh, hh2;
  memcmp(&a, &a2, sizeof(a));
  memcmp(&b, &b2, sizeof(b));
  memcmp(&c, &c2, sizeof(c));
  memset(&a, 0, sizeof(a));
  memset(&b, 0, sizeof(b));
  memset(&c, 0, sizeof(c));
  memset(&e, 0, sizeof(e));
  memcpy(&g, &g2, sizeof(g));
  memcpy(&hh, &hh2, sizeof(hh));
  memcpy(&e, &e2, sizeof(e));
  memset(&u, 0, sizeof(u));
}
REM_EOF
rem_case "raw memory: copy and move" "$TMP/rem/r2.cc" "$TMP/rem/cf_r" c++17 <<'REM_EOF'
r2.cc:16:3: warning: calling 'memset' on a non-trivially default constructible class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r2.cc:17:3: warning: calling 'memset' on a non-trivially default constructible class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r2.cc:18:3: warning: calling 'memset' on a non-trivially default constructible class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r2.cc:19:3: warning: calling 'memset' on a non-trivially default constructible class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r2.cc:20:3: warning: calling 'memcpy' on a non-trivially copyable class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
REM_EOF
cat > "$TMP/rem/r3.cc" <<'REM_EOF'
extern "C" { void *memcpy(void*,const void*,decltype(sizeof 0)); void *memset(void*,int,decltype(sizeof 0)); void *memmove(void*,const void*,decltype(sizeof 0)); }
struct Dt { ~Dt(); int a; };
struct Vf { virtual void f(); };
struct NT { NT(const NT&); NT(); };
struct Mem { NT n; };
struct Der : NT {};
struct Cp { Cp(const Cp&); Cp(); };
struct As { As &operator=(const As&); };
struct MemAs { As a; };
struct MoveAs { MoveAs &operator=(MoveAs&&); };
struct DelC { DelC(const DelC&) = delete; DelC(); };
struct VB : virtual Dt {};
struct MemDt { Dt d; };
struct Ref { int &r; };
struct CM { const int c = 1; };
void h(Dt &dt, Vf &v, Mem &m, Der &de, Cp &cp, MemAs &ma, MoveAs &mv, DelC &dc, VB &vb, MemDt &md, Ref &rf) {
  memcpy(&dt, &dt, sizeof(dt));
  memcpy(&v, &v, sizeof(v));
  memcpy(&m, &m, sizeof(m));
  memcpy(&de, &de, sizeof(de));
  memcpy(&cp, &cp, sizeof(cp));
  memcpy(&ma, &ma, sizeof(ma));
  memcpy(&mv, &mv, sizeof(mv));
  memcpy(&dc, &dc, sizeof(dc));
  memcpy(&vb, &vb, sizeof(vb));
  memcpy(&md, &md, sizeof(md));
  Dt d1; memset(&d1, 0, sizeof(d1)); Vf v1; memset(&v1, 0, sizeof(v1)); Mem m1; memset(&m1, 0, sizeof(m1)); VB vb1; memset(&vb1, 0, sizeof(vb1)); MemDt md1; memset(&md1, 0, sizeof(md1));
}
REM_EOF
rem_case "raw memory: references" "$TMP/rem/r3.cc" "$TMP/rem/cf_r" c++17 <<'REM_EOF'
r3.cc:18:3: warning: calling 'memcpy' on a non-trivially copyable class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:19:3: warning: calling 'memcpy' on a non-trivially copyable class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:20:3: warning: calling 'memcpy' on a non-trivially copyable class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:21:3: warning: calling 'memcpy' on a non-trivially copyable class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:22:3: warning: calling 'memcpy' on a non-trivially copyable class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:25:3: warning: calling 'memcpy' on a non-trivially copyable class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:27:117: warning: calling 'memset' on a non-trivially default constructible class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:27:45: warning: calling 'memset' on a non-trivially default constructible class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
r3.cc:27:81: warning: calling 'memset' on a non-trivially default constructible class is undefined [bugprone-raw-memory-call-on-non-trivial-type]
REM_EOF
cat > "$TMP/rem/cf_v" <<'REM_EOF'
Checks: '-*,portability-template-virtual-member-function'
REM_EOF
cat > "$TMP/rem/v.cc" <<'REM_EOF'
template <class T> struct A { virtual void foo() {} static void s() {} };
void f() { A<int>::s(); }
template <class T> struct B { virtual void a() {} virtual void b() = 0; virtual ~B() {} void c() {} };
int g = sizeof(B<int>);
template <class T> struct C { virtual void x(); };
int h = sizeof(C<int>);
REM_EOF
rem_case "template virtual member function" "$TMP/rem/v.cc" "$TMP/rem/cf_v" c++17 <<'REM_EOF'
v.cc:1:44: warning: unspecified virtual member function instantiation; the virtual member function is not instantiated but it might be with a different compiler [portability-template-virtual-member-function]
v.cc:3:44: warning: unspecified virtual member function instantiation; the virtual member function is not instantiated but it might be with a different compiler [portability-template-virtual-member-function]
v.cc:3:81: warning: unspecified virtual member function instantiation; the virtual member function is not instantiated but it might be with a different compiler [portability-template-virtual-member-function]
v.cc:5:44: warning: unspecified virtual member function instantiation; the virtual member function is not instantiated but it might be with a different compiler [portability-template-virtual-member-function]
REM_EOF
: > "$TMP/rem/my.h"
cat > "$TMP/rem/cf_s" <<'REM_EOF'
Checks: '-*,portability-restrict-system-includes'
CheckOptions:
  portability-restrict-system-includes.Includes: '-*,stdio.h'
REM_EOF
cat > "$TMP/rem/s.cc" <<'REM_EOF'
#include <stdio.h>
#include <stdlib.h>
#include "my.h"
#  include <math.h>
#include <my.h>
#include <vector>
REM_EOF
rem_case "restrict system includes" "$TMP/rem/s.cc" "$TMP/rem/cf_s" c++17 <<'REM_EOF'
s.cc:2:1: warning: system include stdlib.h not allowed [portability-restrict-system-includes]
s.cc:4:1: warning: system include math.h not allowed [portability-restrict-system-includes]
s.cc:6:1: warning: system include vector not allowed [portability-restrict-system-includes]
REM_EOF
cat > "$TMP/rem/cf_t" <<'REM_EOF'
Checks: '-*,fuchsia-temporary-objects'
CheckOptions:
  fuchsia-temporary-objects.Names: 'NS::Foo;Bar;Agg;Tm'
REM_EOF
cat > "$TMP/rem/t.cc" <<'REM_EOF'
namespace NS { struct Foo { Foo(); Foo(int); void m(); int v; }; }
struct Bar { Bar(); ~Bar(); };
struct Agg { int a; };
void take(const NS::Foo &);
NS::Foo make() { return NS::Foo(1); }
NS::Foo glob = NS::Foo(2);
void f() {
  NS::Foo a;
  NS::Foo b(1);
  NS::Foo c = NS::Foo(3);
  take(NS::Foo(4));
  NS::Foo();
  NS::Foo{}.m();
  take(5);
  auto *p = new NS::Foo(6);
  Bar();
  int x = Agg{1}.a;
  const NS::Foo &r = NS::Foo(7);
  make();
}
REM_EOF
rem_case "temporary objects" "$TMP/rem/t.cc" "$TMP/rem/cf_t" c++17 <<'REM_EOF'
t.cc:10:15: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
t.cc:11:8: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
t.cc:12:3: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
t.cc:13:3: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
t.cc:16:3: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t.cc:18:22: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
t.cc:5:25: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
t.cc:6:16: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
REM_EOF
cat > "$TMP/rem/t2.cc" <<'REM_EOF'
namespace NS { struct Foo { Foo(); Foo(int); void m(); int v; }; 
Foo mk() { Foo(1).m(); return Foo(); } }
struct Bar { Bar(); Bar(int); ~Bar(); Bar(const Bar&); static Bar s(); };
// a
// b
struct Der : Bar { Der() : Bar(1) {} Der(int) : Bar{}, m(Bar(2)) {} Bar m; Bar operator()(); };
using NS::Foo;
template <class T> struct Tm { Tm(); Tm(int); };
void take(const Bar &);
void f(bool c) {
  Bar(); Bar{};
  Bar a = Bar(), b = Bar{1};
  Bar d(Bar(3));
  take(c ? Bar(1) : Bar(2));
  auto l = [] { return Bar(); };
  throw Bar();
  Tm<int>(); Tm<int> t; Tm<int>(1); 
  (void)sizeof(Bar(1));
  Bar *p = new Bar(); delete p;
  (void)Bar();
  if (c) Bar(); else Bar();
  for (;;) Bar(4);
}
struct Zed : Tm<int> { Zed() : Tm<int>() {} };
struct Agg { int a; }; int g = Agg{1}.a + Agg().a + Agg{}.a;
decltype(Bar()) *dd;
Bar h(Bar (x), int);
typedef Bar Fn(Bar(int));
REM_EOF
rem_case "temporary object forms" "$TMP/rem/t2.cc" "$TMP/rem/cf_t" c++17 <<'REM_EOF'
t2.cc:11:10: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:11:3: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:12:11: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:12:22: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:15:24: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:16:9: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:17:25: warning: creating a temporary object of type 'Tm<int>' is prohibited [fuchsia-temporary-objects]
t2.cc:17:3: warning: creating a temporary object of type 'Tm<int>' is prohibited [fuchsia-temporary-objects]
t2.cc:20:9: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:21:10: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:21:22: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:25:43: warning: creating a temporary object of type 'Agg' is prohibited [fuchsia-temporary-objects]
t2.cc:26:10: warning: creating a temporary object of type 'Bar' is prohibited [fuchsia-temporary-objects]
t2.cc:2:12: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
t2.cc:2:31: warning: creating a temporary object of type 'NS::Foo' is prohibited [fuchsia-temporary-objects]
REM_EOF
