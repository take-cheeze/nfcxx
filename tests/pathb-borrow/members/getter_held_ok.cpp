// A method that returns a pointer into memory its reference member's object owns (`t[p]`: a vector the member refers to,
// reached through (held 0 0 read)) has the summary (owned 0 shared) with that held entry. Its caller keeps the member's
// referent borrowed for as long as the result lives, as it keeps the object itself borrowed.
// EXIT: 0
// DIAG: (returns (ptr (const (struct "Tok"))) (owned 0 shared) (held 0 0 read))
// ALL: 3
#include <vector>
struct Tok { int k; };
struct Parser {
  const std::vector<Tok> &t;
  unsigned long p;
  Parser(const std::vector<Tok> &v, unsigned long i) : t(v), p(i) {}
  const Tok &peek() const { return t[p]; }
  int kind() const { return peek().k; }
};
int main() {
  std::vector<Tok> toks;
  toks.push_back(Tok{3});
  Parser ps(toks, 0);
  return ps.kind() == 3 ? 0 : 1;
}
