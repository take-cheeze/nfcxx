// EXIT: 1
// Every operation that may move, reallocate, destroy or resize the elements, or hands out the whole range, conflicts with a live element reference.
// DIAG: m_push_back: loan-conflict
// DIAG: m_emplace_back: loan-conflict
// DIAG: m_insert: loan-conflict
// DIAG: m_erase: loan-conflict
// DIAG: m_resize: loan-conflict
// DIAG: m_reserve: loan-conflict
// DIAG: m_clear: loan-conflict
// DIAG: m_assign: loan-conflict
// DIAG: m_pop_back: loan-conflict
// DIAG: m_swap: loan-conflict
// DIAG: m_assign_op: loan-conflict
// DIAG: m_move_ctor: loan-conflict
// DIAG: m_data: loan-conflict
// DIAG: m_begin: loan-conflict
#include <utility>
#include <vector>
extern "C" int m_push_back() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.push_back(7);
  return a;
}
extern "C" int m_emplace_back() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.emplace_back(7);
  return a;
}
extern "C" int m_insert() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.insert(v.begin(), 7);
  return a;
}
extern "C" int m_erase() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.erase(v.begin());
  return a;
}
extern "C" int m_resize() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.resize(100);
  return a;
}
extern "C" int m_reserve() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.reserve(1000);
  return a;
}
extern "C" int m_clear() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.clear();
  return a;
}
extern "C" int m_assign() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.assign(3, 1);
  return a;
}
extern "C" int m_pop_back() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v.pop_back();
  return a;
}
extern "C" int m_swap() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  std::vector<int> o; v.swap(o);
  return a;
}
extern "C" int m_assign_op() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  v = std::vector<int>();
  return a;
}
extern "C" int m_move_ctor() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  std::vector<int> o(std::move(v)); (void)o.size();
  return a;
}
extern "C" int m_data() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  int *d = v.data(); *d = 1;
  return a;
}
extern "C" int m_begin() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  auto it = v.begin(); *it = 1;
  return a;
}
int main() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  return m_push_back();
}
