// The result of such a getter keeps the vector its member refers to borrowed: a push_back that may move the elements
// while the result is still used conflicts with the loan of the constructor that bound the member.
// EXIT: 1
// DIAG: loan-conflict: toks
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
  std::vector<Tok> toks;
  toks.push_back(Tok{3});
  Parser ps(toks, 0);
  const Tok &first = ps.peek();
  toks.push_back(Tok{4});
  return first.k;
}
