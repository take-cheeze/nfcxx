// One variable with C linkage, declared in two namespaces and by an asm label (protobuf's descriptor_unittest.cc).
struct T { int x; };
namespace n {
extern "C" { extern T c_tab; extern int c_arr[]; extern thread_local int c_tl; extern const T c_const; }
int sum() { return c_tab.x + c_arr[1] + c_tl + c_const.x; }
T *address() { return &c_tab; }
}
extern "C" { T c_tab = {5}; int c_arr[3] = {1, 2, 3}; thread_local int c_tl = 9; extern const T c_const; const T c_const = {30}; }
extern int by_label asm("c_arr");
namespace m { static int c_tab = 100; int own() { return c_tab++; } }
int main() {
  if (n::sum() != 46 || n::address() != &c_tab || by_label != 1) return 1;
  c_tab.x = 6; c_tl = 10; by_label = 4;
  return !(n::sum() == 48 && c_arr[0] == 4 && m::own() == 100 && m::own() == 101);
}
