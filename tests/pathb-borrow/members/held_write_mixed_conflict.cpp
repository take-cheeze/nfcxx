// A method that reads through a reference member and writes its own field is a write argument whose member is only
// read, and the read of the member's object still needs its loan: growing the vector the member is bound to between
// two calls is a conflict, not accepted because the method also writes its own field.
// EXIT: 1
// DIAG: loan-conflict: xs
// ALL: 1
#include <vector>
struct Cell {
  const int &r;
  unsigned long p;
  int next() { int x = r + (int)p; p++; return x; }
};
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  Cell c = {xs[0], 0};
  int a = c.next();
  xs.push_back(2);
  return c.next() + a;
}
