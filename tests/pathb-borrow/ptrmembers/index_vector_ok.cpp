// The member points into memory a vector owns: the owner's loan must be live at the call, as for a member that is not indexed.
// EXIT: 0
// DIAG: ok:
// ALL: 3
#include <vector>
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
int main() {
  std::vector<unsigned char> v(4);
  Reader r{v.data(), v.size(), 0};
  return r.byte();
}
