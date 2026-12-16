// EXIT: 1
// DIAG: loan-conflict
// push_back invalidates a deque's iterators: one used afterwards is reported.
#include <deque>
int main() {
  std::deque<int> d;
  d.push_back(1);
  auto it = d.begin();
  d.push_back(2);
  return *it;
}
