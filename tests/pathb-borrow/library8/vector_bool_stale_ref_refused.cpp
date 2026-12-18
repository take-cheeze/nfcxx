// EXIT: 1
// DIAG: loan-conflict
// A _Bit_reference points into the vector's bits: push_back may reallocate them, and the assignment uses the pointer afterwards.
#include <vector>
int main() {
  std::vector<bool> v(4, false);
  auto r = v[0];
  v.push_back(true);
  r = true;
  return 0;
}
