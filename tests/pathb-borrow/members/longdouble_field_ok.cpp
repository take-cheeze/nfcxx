// A struct with a long double member has a layout too: the member is the 16-byte object the IR holds it as (every store of one
// writes the 16 bytes, the padding zeroed). Functions that take the struct by reference have summaries.
// EXIT: 0
// ALL: 0
struct Acc { long double sum; int n; };
void add(Acc &a, long double v) { a.sum += v; a.n++; }
long double mean(const Acc &a) { return a.sum / a.n; }
long double &total(Acc &a) { return a.sum; }
int main() {
  Acc a;
  a.sum = 0;
  a.n = 0;
  add(a, 3);
  add(a, 5);
  total(a) += 4;
  return (int)mean(a) - 6;
}
