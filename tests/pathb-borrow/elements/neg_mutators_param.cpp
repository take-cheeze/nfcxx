// EXIT: 1
// Every operation that may move, reallocate, destroy or resize the elements, or hands out the whole range, conflicts with a live element reference.
// The vector is a reference parameter: the functions' contracts are declared, so their bodies are checked against them. (begin()
// takes the vector as an address only and the iterator shares the parameter's loan with the element reference, as before.)
// DIAG: m_push_back: inactive-loan
// DIAG: m_emplace_back: inactive-loan
// DIAG: m_insert: inactive-loan
// DIAG: m_erase: inactive-loan
// DIAG: m_resize: inactive-loan
// DIAG: m_reserve: inactive-loan
// DIAG: m_clear: inactive-loan
// DIAG: m_assign: inactive-loan
// DIAG: m_pop_back: inactive-loan
// DIAG: m_swap: inactive-loan
// DIAG: m_assign_op: inactive-loan
// DIAG: m_move_ctor: inactive-loan
// DIAG: m_data: inactive-loan
// CONTRACT: (call-effects "m_push_back" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_emplace_back" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_insert" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_erase" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_resize" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_reserve" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_clear" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_assign" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_pop_back" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_swap" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_assign_op" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_move_ctor" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
// CONTRACT: (call-effects "m_data" (returns int) (may-throw) (noescape) (closed) (args (write (struct "_ZSt6vectorIiSaIiEE"))))
#include <utility>
#include <vector>
extern "C" int m_push_back(std::vector<int> &v) {
  int &a = v[1];
  v.push_back(7);
  return a;
}
extern "C" int m_emplace_back(std::vector<int> &v) {
  int &a = v[1];
  v.emplace_back(7);
  return a;
}
extern "C" int m_insert(std::vector<int> &v) {
  int &a = v[1];
  v.insert(v.begin(), 7);
  return a;
}
extern "C" int m_erase(std::vector<int> &v) {
  int &a = v[1];
  v.erase(v.begin());
  return a;
}
extern "C" int m_resize(std::vector<int> &v) {
  int &a = v[1];
  v.resize(100);
  return a;
}
extern "C" int m_reserve(std::vector<int> &v) {
  int &a = v[1];
  v.reserve(1000);
  return a;
}
extern "C" int m_clear(std::vector<int> &v) {
  int &a = v[1];
  v.clear();
  return a;
}
extern "C" int m_assign(std::vector<int> &v) {
  int &a = v[1];
  v.assign(3, 1);
  return a;
}
extern "C" int m_pop_back(std::vector<int> &v) {
  int &a = v[1];
  v.pop_back();
  return a;
}
extern "C" int m_swap(std::vector<int> &v) {
  int &a = v[1];
  std::vector<int> o; v.swap(o);
  return a;
}
extern "C" int m_assign_op(std::vector<int> &v) {
  int &a = v[1];
  v = std::vector<int>();
  return a;
}
extern "C" int m_move_ctor(std::vector<int> &v) {
  int &a = v[1];
  std::vector<int> o(std::move(v)); (void)o.size();
  return a;
}
extern "C" int m_data(std::vector<int> &v) {
  int &a = v[1];
  int *d = v.data(); *d = 1;
  return a;
}
int main() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  return m_push_back(v);
}
