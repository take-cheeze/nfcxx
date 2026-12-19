// EXIT: 1
// DIAG: loan-conflict
// A reference to an element survives a push_front in C++, but the contract takes the deque exclusively for every
// mutator (the checker cannot say "references stay, iterators do not"), so the reference used afterwards is reported.
#include <deque>
int main() {
  std::deque<int> d;
  d.push_back(1);
  int &r = d.front();
  d.push_front(2);
  return r;
}
