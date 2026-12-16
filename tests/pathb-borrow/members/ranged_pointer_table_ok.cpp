// A pointer loaded through a dynamic index from a local table of string literals is one of the pointers the table holds
// (every element is stored and initialized), so it can be passed to strlen. It had unknown provenance and the call was
// refused.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 0
#include <cstring>
int pick(int i) {
  const char *table[3] = {"f32", "s32", "u32"};
  return static_cast<int>(std::strlen(table[i % 3]));
}
int main() { return pick(1) == 3 ? 0 : 1; }
