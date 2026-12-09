// EXPECT: 0
// Path B: the induction pass (QBE's ivsr, 3rd/qbe licm.c) gave up on a loop after it had already rewritten a use of
// the scaled index after the loop. Here the body reads the table at two bases (the second and first byte of an entry),
// so nothing is strengthened. The return after the loop read a temporary that nothing defined. This is the keyword
// loop of SQLite's sqlite3JoinType, and SQLite built by Path B crashed on every JOIN. The exit code is the number of
// wrong results.
#include <cstdio>

struct Key {
  unsigned char i, n, code;
};

__attribute__((noinline)) int join_type(int n, const char* z) {
  static const Key keys[] = {{0, 7, 4}, {6, 4, 40}, {10, 5, 32}, {14, 5, 48}};
  const char* text = "naturaleftouterright";
  for (int j = 0; j < 4; j++)
    if (n == keys[j].n && text[keys[j].i] == z[0]) return keys[j].code;
  return 64;
}

int main() {
  int bad = 0;
  bad += join_type(4, "left") != 40;
  bad += join_type(5, "outer") != 32;
  bad += join_type(5, "right") != 48;
  bad += join_type(7, "natural") != 4;
  bad += join_type(4, "full") != 64;
  bad += join_type(9, "x") != 64;
  std::printf("%d\n", bad);
  return bad;
}
