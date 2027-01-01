// What a restrict(amp) function may not contain (docs/notes/amp.md). This must not build. tests/amp/run.sh compiles it
// once and wants, on every line that ends in "ERR: text", an error that says text, and no error on any other line.
#include <amp.h>
#include <typeinfo>
using namespace concurrency;

// unsupported types: parameters, results, locals, members
void plain_char() restrict(amp) { char c = 0; (void)c; }                                  // ERR: type "char"
void unsigned_char(unsigned char) restrict(amp) {}                                        // ERR: type "unsigned char"
signed char signed_char() restrict(amp) { return 0; }                                     // ERR: type "signed char"
void wide() restrict(amp) { wchar_t w = 0; (void)w; }                                     // ERR: type "wchar_t"
void utf16() restrict(amp) { char16_t w = 0; (void)w; }                                   // ERR: type "char16_t"
void utf32() restrict(amp) { char32_t w = 0; (void)w; }                                   // ERR: type "char32_t"
void both_short() restrict(cpu, amp) { short s = 0; (void)s; }                            // ERR: type "short"
void long_long() restrict(amp) { long long s = 0; (void)s; }                              // ERR: type "long long"
void long_double() restrict(amp) { long double s = 0; (void)s; }                          // ERR: type "long double"
int cast(int i) restrict(amp) { return static_cast<short>(i); }                           // ERR: type "short"
struct Chars { char c; int i; };
int chars(Chars& s) restrict(amp) { return s.i; }                                         // ERR: type "Chars
struct Pointer { int* p; };
void pointer_member() restrict(amp) { Pointer s{}; (void)s; }                             // ERR: type "Pointer"
struct Bools { bool a; bool b; };
void packed_bool() restrict(amp) { Bools s{}; (void)s; }                                  // ERR: type "Bools"
struct Bits { int a : 3; };
void bit_field() restrict(amp) { Bits s{}; (void)s; }                                     // ERR: type "Bits"
void pointer_pointer(int** p) restrict(amp) {}                                            // ERR: type "int **"
void function_pointer(void (*p)()) restrict(amp) {}                                       // ERR: type "void (*)()"
struct X { int x; };
int member_pointer(X s) restrict(amp) { int X::*m = &X::x; return s.*m; }                 // ERR: pointer to member
void varargs(int, ...) restrict(amp) {}                                                   // ERR: variable argument list
template <class T> void generic(T x) restrict(amp) { T y = x; (void)y; }                  // ERR: type "short"
void instantiates() restrict(amp) { generic((short)1); }                                  // ERR: type "short"

// virtual functions, bases and calls
struct Virtual { virtual void g() restrict(amp) {} };                                     // ERR: virtual function
struct Polymorphic { virtual ~Polymorphic() {} };
struct Derived : Polymorphic {};
void polymorphic() restrict(amp) { Polymorphic s; (void)s; }                              // ERR: type "Polymorphic"
struct Base {};
struct VirtualBase : virtual Base {};
void virtual_base() restrict(amp) { VirtualBase s; (void)s; }                             // ERR: type "VirtualBase"

// statements and expressions
int recursion(int n) restrict(amp) { return n ? recursion(n - 1) : 0; }                   // ERR: recursion
void throws() restrict(amp) { throw 1; }                                                  // ERR: throw
void tries() restrict(amp) { try {} catch (...) {} }                                      // ERR: try and catch
void news() restrict(amp) { new int(1); }                                                 // ERR: new or delete
void deletes(int* p) restrict(amp) { delete p; }                                          // ERR: new or delete
void gotos() restrict(amp) { goto l;                                                      // ERR: goto
  l:; }                                                                                   // ERR: a label
void downcast(Polymorphic* b) restrict(amp) { dynamic_cast<Derived*>(b); }                // ERR: dynamic_cast
void types(int i) restrict(amp) { typeid(i); }                                            // ERR: typeid
void assembly() restrict(amp) { asm("nop"); }                                             // ERR: asm

// variables
int global;
int reads_global() restrict(amp) { return global; }                                       // ERR: global or static variable
void writes_global() restrict(cpu, amp) { global = 1; }                                   // ERR: global or static variable
int static_local() restrict(amp) { static int n = 0; return n; }                          // ERR: static local variable

// a cpu, amp caller of a split pair needs the same return type
int split_result() restrict(cpu) { return 1; }
long split_result() restrict(amp) { return 2; }
void splits() restrict(cpu, amp) { split_result(); }                                      // ERR: overloaded function

// lambdas and kernels
void inner() restrict(amp) { auto g = [] { short s = 1; return s + 0; }; g(); }           // ERR: type "short"
int main() {
  int out[1];
  array_view<int, 1> v(1, out);
  char c = 1;
  int x = 1;
  int* p = &x;
  parallel_for_each(v.extent, [=](index<1> i) restrict(amp) { v[i] = c; });               // ERR: char"
  parallel_for_each(v.extent, [=](index<1> i) restrict(amp) { v[i] = *p; });              // ERR: captured pointer
}
