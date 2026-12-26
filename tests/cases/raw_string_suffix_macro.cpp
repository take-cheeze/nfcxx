// PATHB-ONLY: a raw string with a suffix in a macro argument
// EXPECT: 0
// a raw string literal of several lines with a suffix, as a macro's argument: its line ends stay line ends
struct sv { const char *p; unsigned long n; };
constexpr sv operator""_sv(const char *p, unsigned long n) { return {p, n}; }
constexpr bool same(sv a, sv b) {
  if (a.n != b.n) return false;
  for (unsigned long i = 0; i < a.n; i++) if (a.p[i] != b.p[i]) return false;
  return true;
}
#define ID(...) __VA_ARGS__
#define TEXT(...) #__VA_ARGS__
#define TEXT2(...) TEXT(__VA_ARGS__)
constexpr sv plain = R"(a
b)"_sv;
constexpr sv once = ID(R"(a
b)"_sv);
constexpr sv twice = ID(ID(R"x(a
\n"b
)x"_sv));
constexpr char text[] = TEXT(R"(a
"\)"_sv);
constexpr char text2[] = TEXT2(R"(a
"\)"_sv);
static_assert(same(plain, "a\nb"_sv));
static_assert(same(once, "a\nb"_sv));
static_assert(same(twice, "a\n\\n\"b\n"_sv));
static_assert(same({text, sizeof text - 1}, "R\"(a\n\"\\)\"_sv"_sv));
static_assert(same({text2, sizeof text2 - 1}, "R\"(a\n\"\\)\"_sv"_sv));
// (a number with a suffix is no raw string)
constexpr int operator""_n(unsigned long long v) { return (int)v; }
static_assert(ID(12\
34_n) == 1234);
int main() { return 0; }
