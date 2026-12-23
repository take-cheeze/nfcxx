#include <cstdio>
#include <string>
#pragma omp declare reduction(cat : std::string : omp_out += omp_in)
int main() { std::string s = "=", r[12]; int n = 0, k[12];
#pragma omp parallel for reduction(inscan, cat : s) reduction(inscan, + : n)
  for (int i = 0; i < 12; ++i) { { std::string t(i % 3 + 8, char('a' + i)); s += t; n += t.size(); }
#pragma omp scan inclusive(s, n)
    { r[i] = s; k[i] = n; } }
  for (int i = 0; i < 12; i += 3) printf("%s %d\n", r[i].c_str(), k[i]);
  printf("%s %d\n", s.c_str(), n);
#pragma omp parallel for reduction(inscan, cat : s)
  for (int i = 0; i < 12; ++i) { r[i] = s;
#pragma omp scan exclusive(s)
    s += char('0' + i % 10); }
  printf("%zu %zu %s\n", r[0].size(), r[11].size(), s.c_str()); }
