// ... and after the vector the member refers to has gone out of scope the result is dangling.
// EXIT: 1
// DIAG: inactive-loan
// ALL: 1
#include <vector>
struct Tok { int k; };
struct Parser {
  const std::vector<Tok> &t;
  unsigned long p;
  Parser(const std::vector<Tok> &v, unsigned long i) : t(v), p(i) {}
  const Tok &peek() const { return t[p]; }
};
int main() {
  const Tok *keep;
  {
    std::vector<Tok> toks;
    toks.push_back(Tok{3});
    Parser ps(toks, 0);
    keep = &ps.peek();
  }
  return keep->k;
}
