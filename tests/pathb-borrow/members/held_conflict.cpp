// A method that writes through a reference member needs that object exclusively at the call: an element reference of
// the vector still in use conflicts with the push_back the method makes.
// EXIT: 1
// DIAG: loan-conflict: xs
// ALL: 1
#include <vector>
struct Pusher {
  std::vector<int> &v;
  void add(int x) { v.push_back(x); }
};
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  int &e = xs[0];
  Pusher p = {xs};
  p.add(2);
  return e;
}
