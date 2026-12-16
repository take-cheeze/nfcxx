// EXIT: 1
// DIAG: loan-conflict
// Mutating a deque while iterating it.
#include <deque>
int main() {
  std::deque<int> d;
  d.push_back(1);
  int t = 0;
  for (int x : d) {
    t += x;
    d.pop_front();
  }
  return t;
}
