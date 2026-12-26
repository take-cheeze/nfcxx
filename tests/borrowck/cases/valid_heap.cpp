// Programs that release heap memory and are right: nothing is reported (the walk of --heap-use, docs/notes/pathb-borrowck.md).
#include <algorithm>
#include <map>
#include <string>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

struct Node { int v; Node *next; };
struct Holder { int *p; ~Holder() { delete p; } void set(int n) { delete p; p = new int(n); } };

static int list(int n) { // the next pointer is read before the node is released
  Node *head = nullptr;
  for (int i = 0; i < n; i++) head = new Node{i, head};
  int s = 0;
  while (head) { Node *next = head->next; s += head->v; delete head; head = next; }
  return s;
}

static int again(int n) { // another object in the same variable
  int *p = new int(n), s = 0;
  for (int i = 0; i < 3; i++) { s += *p; delete p; p = new int(n + i); }
  s += *p;
  delete p;
  p = nullptr;
  delete p;
  if (p) s += *p;
  return s;
}

static int owned(int n, bool own) { // released on some paths only, which the last read is not on
  int *p = own ? new int(n) : &n;
  int s = *p;
  if (own) delete p;
  if (!own) s += *p;
  return s;
}

static void replace(int *&p, int n) { delete p; p = new int(n); }
static int by_reference(int n) {
  int *p = new int(1), **pp = &p;
  replace(p, n);
  int s = *p;
  delete *pp;
  *pp = new int(n + 1);
  s += **pp + *p;
  delete p;
  return s;
}

static int member(int n) { Holder h{new int(1)}; h.set(n); int s = *h.p; h.set(n + 1); return s + *h.p; }

static int jumps(int n) {
  int *p = new int(n), s = 0;
again:
  s += *p;
  delete p;
  p = new int(n);
  if (++n < 5) goto again;
  switch (n) { case 5: delete p; p = new int(7); break; default: s++; }
  s += *p;
  delete p;
  return s;
}

static int unique(int n) {
  auto a = std::make_unique<int>(n);
  int *p = a.get();
  auto b = std::move(a);
  int s = *p + *b;
  if (a) s += *a;
  a = std::make_unique<int>(2);
  s += *a;
  b.reset(new int(3));
  s += *b;
  a.swap(b);
  s += *a + *b;
  p = a.release();
  s += *p;
  a.reset(p);
  a = std::move(b);
  s += *a;
  std::vector<std::unique_ptr<int>> v;
  v.push_back(std::move(a));
  a.reset(new int(4));
  return s + *v[0] + *a;
}

static std::unique_ptr<int> pass(std::unique_ptr<int> p) { ++*p; return p; }
static int through(int n) { auto a = std::make_unique<int>(n); a = pass(std::move(a)); return *a; }

static int shared(int n) {
  int *p;
  std::shared_ptr<int> keep;
  { auto s = std::make_shared<int>(n); keep = s; p = s.get(); }
  { auto s = keep; keep.reset(); keep = s; }
  return *p;
}

struct Self : std::enable_shared_from_this<Self> { int v; explicit Self(int n) : v(n) {} std::shared_ptr<Self> me() { return shared_from_this(); } };
static int from_this(int n) { std::shared_ptr<Self> k; Self *p; { auto s = std::make_shared<Self>(n); p = s.get(); k = p->me(); } return p->v; }

struct Guard { int **p; ~Guard() { delete *p; *p = nullptr; } };
static int thrown(int n) {
  int *p = new int(n), s = 0;
  try { delete p; p = new int(n + 1); if (n) throw std::runtime_error("x"); s = *p; } catch (const std::exception &) { s = *p + 1; }
  { Guard g{&p}; s += *p; }
  if (!p) p = new int(4);
  s += *p;
  std::free(p == nullptr ? nullptr : std::malloc(4));
  delete p;
  return s;
}

static int grown(int n) {
  int *p = static_cast<int *>(std::malloc(4));
  *p = n;
  if (int *q = static_cast<int *>(std::realloc(p, 400))) p = q;
  int s = *p;
  std::free(p);
  return s;
}

// The array of a list lives as long as the list that is made of it, and a copy of the list names the same array.
static const int *first(std::initializer_list<int> l) { return l.begin(); }
static int sum(std::initializer_list<int> l) { int s = 0; for (int x : l) s += x; return s; }
static int lists(int n) {
  std::initializer_list<int> l = {n, 2};
  const int *p;
  { auto copy = l; p = copy.begin(); }
  int s = *p;
  for (int i = 0; i < 2; i++) { auto q = {i, 3}; for (int x : q) s += x; }
  for (int x : {n, 4}) s += x;
  for (const int *i = l.begin(); i != l.end(); ++i) s += *i;
  s += *first(l) + *first({n, 3}) + sum(l) + sum({n, 2}) + sum({});
  l = {};
  return s + static_cast<int>(l.size());
}

// A container reached through a reference into another one, that an erase or insert changes: the reference is still good.
static int nested(const std::string &k) {
  std::map<std::string, std::vector<std::string>> m;
  m[k].push_back(k);
  std::vector<std::string> &cs = m[k];
  cs.erase(cs.begin(), cs.end());
  cs.push_back(k);
  cs.erase(std::remove_if(cs.begin(), cs.end(), [&](const std::string &c) { return c != k; }), cs.end());
  cs.push_back(k);
  std::vector<std::vector<int>> rows(2);
  std::vector<int> &row = rows[1];
  row.push_back(1);
  row.insert(row.begin(), 2);
  row.erase(row.begin());
  row.push_back(3);
  return static_cast<int>(cs.size() * 10 + row.size());
}

// Loops whose rounds are counted: a delete in one round and no use in a later one.
static int counted(int n) {
  int s = 0, *p = new int(n), *a[3];
  for (int i = 0; i < 3; i++) { int *q = new int(i); s += *q; delete q; }
  for (int i = 0; i < 3; i++) { s += *p; delete p; p = new int(i); }
  for (int i = 0; i < 3; i++) if (i == 2) delete p; else s += *p;
  for (int i = 0; i < 3; i++) a[i] = new int(i);
  for (int i = 0; i < 3; i++) { s += *a[i]; delete a[i]; }
  p = new int(1);
  for (int i = 0; i < 3; i++) { s += *p; if (s > n) { delete p; break; } }
  int k = 0;
  p = new int(2);
  while (k < 2) { k++; if (k == 1) continue; delete p; return s; }
  return 0;
}

int main() {
  if (counted(4) != 16) return 1;
  int s = list(4) + again(2) * 3 + owned(1, true) + owned(2, false) + by_reference(5) + member(6) + jumps(3) + unique(1) + through(4) +
          shared(9) + from_this(3) + thrown(2) + grown(8) + lists(1) + nested("a");
  return s == 192 ? 0 : 1;
}
