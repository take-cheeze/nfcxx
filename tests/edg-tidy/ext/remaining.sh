# remaining: sourced by ../run.sh (uses $BIN, $TMP and the assert_ helpers).
# Expected lines are clang-tidy 23's.

mkdir -p "$TMP/rem"

# rem_case LABEL FILE CONFIG STD: the warnings must equal those on stdin.
rem_case() {
  local label="$1" file="$2" cfg="$3" std="$4" got want
  got=$("$BIN" "--config-file=$cfg" "$file" -- "-std=$std" 2>&1 | grep -E '(warning|error):' |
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
