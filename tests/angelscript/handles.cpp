// nfcasbind (lib/asbind) with std::function results and data members and arrays of handles, against the real AngelScript
// engine: a returned std::function is a funcdef handle the script calls (a native callable through a delegate of the hidden
// nfcasbind_native type, a script function as itself), a std::function member is a pair of property accessors (set from the
// script and from the host, read back), and std::vector<T *> of a counted or nocount reference type is array<T@> in, through a
// non-const reference and as a result (also as a callback's parameter and result), every object freed in the end.
// tests/angelscript/run.sh builds it like game.cpp and compares the output with handles.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace handles {
struct [[=nfcasbind::ref]] Item {
  inline static int live = 0;
  std::string name;
  int value;
  Item(const std::string &n, int v) : name(n), value(v) { live++; }
  ~Item() { live--; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
  int count() const { return refs; }
private:
  int refs = 1;
};

// a host-owned type: no counting
struct [[=nfcasbind::nocount]] Slot {
  int id;
};
inline Slot first{1}, second{2};

int total(const std::vector<Item *> &items)
{
  int t = 0;
  for (Item *i : items) t += i->value;
  return t;
}
// changes the items, reverses them and repeats the first: the script's array gets the new order
void double_all(std::vector<Item *> &items)
{
  for (Item *i : items) i->value *= 2;
  std::reverse(items.begin(), items.end());
  if (!items.empty()) items.push_back(items.front());
}
std::vector<Item *> heavy(std::vector<Item *> items, int min)
{
  std::vector<Item *> v;
  for (Item *i : items)
    if (i->value >= min) v.push_back(i);
  return v;
}

// keeps its items counted
struct [[=nfcasbind::ref]] Bag {
  inline static int live = 0;
  Bag() { live++; }
  ~Bag()
  {
    for (Item *i : items) i->release();
    live--;
  }
  void put(Item *i)
  {
    i->add_ref();
    items.push_back(i);
  }
  std::vector<Item *> contents() const { return items; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
private:
  std::vector<Item *> items;
  int refs = 1;
};

std::vector<Slot *> slots() { return {&first, &second}; }
int slot_sum(const std::vector<Slot *> &s)
{
  int t = 0;
  for (Slot *p : s) t += p->id;
  return t;
}

// a native callable, its copies counted
struct Adder {
  inline static int live = 0;
  int n;
  Adder(int n) : n(n) { live++; }
  Adder(const Adder &o) : n(o.n) { live++; }
  ~Adder() { live--; }
  int operator()(int v) const { return v + n; }
};
std::function<int(int)> adder(int n) { return Adder(n); }
int adders() { return Adder::live; }
std::function<int(int)> echo(std::function<int(int)> f) { return f; }
std::function<int(int)> compose(std::function<int(int)> f, std::function<int(int)> g)
{
  return [f, g](int v) { return f(g(v)); };
}
int visit(const std::vector<Item *> &items, const std::function<int(const std::vector<Item *> &)> &f) { return f(items); }
std::function<std::vector<Item *>(const std::vector<Item *> &)> reverser()
{
  return [](const std::vector<Item *> &v) { return std::vector<Item *>(v.rbegin(), v.rend()); };
}

struct [[=nfcasbind::ref]] Button {
  inline static int live = 0;
  std::string label;
  std::function<void(int)> on_click;
  std::function<int(int)> transform;
  Button(const std::string &l) : label(l) { live++; }
  ~Button() { live--; }
  void click(int n)
  {
    if (on_click) on_click(transform ? transform(n) : n);
  }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
private:
  int refs = 1;
};
// the host sets a member to a native callable
void wire(Button *b) { b->transform = Adder(100); }
} // namespace handles

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
int clicks = 0;
int twice(int v) { return 2 * v; }
string names(const array<Item@> &in v)
{
  string s;
  for (uint i = 0; i < v.length(); i++) s += (i > 0 ? " " : "") + v[i].name + "=" + v[i].value;
  return s;
}
void main() {
  Item@ a = Item("a", 1), b = Item("b", 5), c = Item("c", 10);
  array<Item@> items = {a, b, c};
  print("total: " + total(items));
  double_all(items);
  print("doubled: " + names(items) + " count(c)=" + c.count());
  array<Item@>@ h = heavy(items, 10);
  print("heavy: " + names(h) + " count(c)=" + c.count());
  @h = null;
  Bag@ bag = Bag();
  bag.put(a);
  bag.put(c);
  print("bag: " + names(bag.contents()) + " count(a)=" + a.count());
  array<Slot@>@ s = slots();
  print("slots: " + s.length() + " sum=" + slot_sum(s) + " " + (s[0] is first) + " " + (s[1] is second));

  fn_int_int@ add5 = adder(5);
  print("adder: " + add5(1) + " " + add5(10));
  fn_int_int@ t = twice;
  fn_int_int@ same = echo(twice);
  print("echo: " + (same is t) + " " + same(4) + " " + echo(add5)(1));
  // the native callable comes back unwrapped, and leaves in a new delegate holding a copy
  fn_int_int@ e5 = echo(add5);
  print("echo native: " + (e5 is add5) + " " + e5(2) + " adders=" + adders());
  fn_int_int@ both = compose(add5, twice);
  print("compose: " + both(3) + " " + compose(function(v) { return v * 10; }, add5)(1));
  print("visit: " + visit(items, function(v) { return v.length() * 100 + v[0].value; }));
  fn_array_Item_h_array_Item_h_in@ r = reverser();
  print("reverser: " + names(r(items)));
  fn_int_int@ none = echo(null);
  print("null: " + (none is null));

  Button@ btn = Button("ok");
  print("unset: " + (btn.on_click is null) + " " + (btn.transform is null));
  @btn.on_click = function(n) { clicks += n; };
  btn.click(3);
  btn.click(4);
  fn_void_int@ back = btn.on_click;
  back(10);
  print("button: clicks=" + clicks);
  wire(btn);
  btn.click(1);
  fn_int_int@ tr = btn.transform;
  print("transform: " + tr(7) + " clicks=" + clicks);
  @btn.transform = twice;
  btn.click(1);
  fn_int_int@ tr2 = btn.transform;
  print("transform: " + (tr2 is t) + " clicks=" + clicks);
  @btn.transform = add5;
  btn.click(1);
  print("transform: " + btn.transform(0) + " clicks=" + clicks);
  @btn.on_click = null;
  btn.click(1);
  print("cleared: " + (btn.on_click is null) + " clicks=" + clicks);
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^handles>(e);
  std::printf("registration failures: %d\n", failed);
  std::printf("funcdefs:");
  for (asUINT i = 0; i < e->GetFuncdefCount(); i++) std::printf(" %s", e->GetFuncdefByIndex(i)->GetFuncdefSignature()->GetDeclaration());
  std::printf("\n");

  asIScriptModule *mod = e->GetModule("handles", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("handles", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }

  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) {
    std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
    return 1;
  }
  ctx->Release();
  std::printf("host: after main items=%d bags=%d buttons=%d adders=%d\n", handles::Item::live, handles::Bag::live,
              handles::Button::live, handles::Adder::live);
  e->ShutDownAndRelease();
  std::printf("host: live items=%d bags=%d buttons=%d adders=%d\n", handles::Item::live, handles::Bag::live, handles::Button::live,
              handles::Adder::live);
  bool ok = failed == 0 && handles::Item::live == 0 && handles::Bag::live == 0 && handles::Button::live == 0 && handles::Adder::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
