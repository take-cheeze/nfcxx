// EXIT: 0
// DIAG: ok: local lifetime checks passed
// std::deque members first-party code calls, all within one function: checked, not refused.
#include <deque>
int main() {
  std::deque<int> d;
  d.push_back(1);
  d.push_back(2);
  d.push_front(0);
  int t = d[0] + d.at(1) + d.front() + d.back() + (int)d.size() + (d.empty() ? 1 : 0);
  d[1] = 5;
  for (auto &x : d) t += x;
  auto it = d.begin();
  ++it;
  if (it != d.end()) t += *it;
  d.insert(d.begin(), 7);
  d.erase(d.begin());
  d.pop_back();
  d.pop_front();
  std::deque<int> e(d);
  e = d;
  e.swap(d);
  d.clear();
  return t > 0 ? 0 : 1;
}
