// The vector grows while the reader that points into its elements is still used: the elements moved.
// EXIT: 1
// DIAG: loan-conflict: v
// ALL: 1
#include <vector>
struct Reader {
  const unsigned char *p;
  unsigned long n, pos;
  unsigned char byte() { return pos < n ? p[pos++] : 0; }
};
int main() {
  std::vector<unsigned char> v(4);
  Reader r{&v[0], 4, 0};
  v.push_back(1);
  return r.byte();
}
