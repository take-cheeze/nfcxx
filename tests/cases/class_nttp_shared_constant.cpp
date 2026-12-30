// EXPECT: 42
// NFCXX-FLAGS: -std=c++20
// A class-type template argument used by two templates: C<P>, and f<P> whose return type names C<P>. The two
// argument lists share the aggregate under the argument's value, and the front end's lowering met it twice
// (assertion in prelower_class_in_aggregate). The shape is sceptre::match<"...">.
template <unsigned long N> struct FS {
  char d[N]{};
  constexpr FS(const char (&s)[N]) { for (unsigned long i = 0; i < N; ++i) d[i] = s[i]; }
};
struct CV { const char* sv{}; bool matched = false; };
template <unsigned long N> struct MR { bool ok = false; CV caps[N]{}; };
template <FS P> struct C { static constexpr unsigned long k = sizeof(P.d) - 5; static constexpr char c = P.d[1]; };
template <FS P> auto f() -> MR<C<P>::k> { return {}; }
template <FS P> auto g(const char* s) -> MR<C<P>::k> { MR<C<P>::k> r{}; r.ok = s[1] == C<P>::c; r.caps[0] = CV{s, true}; return r; }
int main() {
  int r = 0;
  if (!f<"hello">().ok) r += 2;
  auto m = g<"hello">("jelly");
  if (m.ok && m.caps[0].matched && m.caps[0].sv[4] == 'y') r += 40;
  if (g<"world">("jelly").ok) r += 100;
  return r;
}
