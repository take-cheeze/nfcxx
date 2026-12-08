// nfcasbind (lib/asbind) with smart pointers to counted reference types, against the real AngelScript engine: a
// std::shared_ptr<T>, an nfcasbind::ref_ptr<T> or (as a result) a std::unique_ptr<T> of a counted type is T's plain handle
// `T@`, the object's own count keeping it alive for every holder:
// - parameters by value and by const reference (null: an empty pointer; `const Node@` for a pointer to const), results (a
//   shared_ptr the host keeps, one nfcasbind::make_shared or nfcasbind::share made, a ref_ptr, a unique_ptr whose reference
//   the script takes over, null), methods of a counted type and its factory, a value type's constructor;
// - lifetimes: an object the script made held only by the host's shared_ptr or ref_ptr after the script dropped its handles,
//   one the host made held only by the script's handles after the host dropped its pointers, each deleted (and said so) when
//   its last holder goes, and every count at 0 in the end;
// - a shared_ptr not backed by its object's count (std::make_shared): refused as a result, a data member's value, an array's
//   element and a callback's argument (a script exception the script catches; the callback is not run), never deleting an
//   object the script holds;
// - data members as property accessors (a shared_ptr, a ref_ptr, a vector of shared_ptrs; a unique_ptr member left out), a
//   unique_ptr parameter left out;
// - std::function callbacks taking and returning smart pointers (a script function, a lambda, a native callable the script
//   gets), the funcdef shared with a raw pointer's of the same script signature;
// - std::vector of shared_ptrs and ref_ptrs as array<T@> in and out; a garbage collected type whose ref_ptr fields the
//   collector follows (a cycle through them collected).
// tests/angelscript/run.sh builds it like game.cpp and compares the output with smartptrs.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <array>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sp {
// a counted type that says when it goes
struct [[=nfcasbind::ref]] Node {
  inline static int live = 0;
  std::string name;
  Node(const std::string &n) : name(n) { live++; }
  ~Node()
  {
    live--;
    std::printf("host: ~Node %s\n", name.c_str());
  }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }
  int uses() const { return refs; }

private:
  int refs = 1;
};

// what the host keeps (not global properties: a namespace variable of a smart pointer type is a pair of property accessors,
// smartptrs2.cpp)
inline std::shared_ptr<Node> held;
inline nfcasbind::ref_ptr<Node> kept;
inline std::vector<std::shared_ptr<Node>> stock;
inline Node *host_node = nullptr; // a raw pointer the host owns a reference through

// shared_ptr parameters (by value, const reference, to const) and results
inline void hold(std::shared_ptr<Node> p) { held = std::move(p); }
inline void hold_ref(const std::shared_ptr<Node> &p) { held = p; }
inline std::shared_ptr<Node> held_node() { return held; }
inline const std::shared_ptr<Node> &held_cref() { return held; }
inline void drop() { held.reset(); }
inline std::string name_of(std::shared_ptr<const Node> p) { return p ? p->name : "null"; }
inline bool backed(const std::shared_ptr<Node> &p) { return nfcasbind::count_backed(p); }
inline long held_use_count() { return held.use_count(); }
inline std::shared_ptr<Node> make_counted(const std::string &n) { return nfcasbind::make_shared<Node>(n); }
inline std::shared_ptr<Node> make_foreign(const std::string &n) { return std::make_shared<Node>(n); }
inline std::shared_ptr<Node> share_host() { return nfcasbind::share(host_node); }
inline std::shared_ptr<const Node> as_const(std::shared_ptr<Node> p) { return p; }
inline std::shared_ptr<Node> nothing() { return nullptr; }

// ref_ptr
inline void keep(nfcasbind::ref_ptr<Node> p) { kept = std::move(p); }
inline nfcasbind::ref_ptr<Node> kept_node() { return kept; }
inline nfcasbind::ref_ptr<Node> make_kept(const std::string &n) { return nfcasbind::make_ref<Node>(n); }
inline void unkeep() { kept.reset(); }

// unique_ptr: a result transfers the reference; a parameter is left out
inline std::unique_ptr<Node> fresh(const std::string &n) { return std::make_unique<Node>(n); }
inline std::unique_ptr<Node> no_fresh() { return nullptr; }
inline void sink(std::unique_ptr<Node> p) { (void)p; }
// also left out: a weak_ptr, a non-const reference to a shared_ptr, an optional of a unique_ptr, a std::array of them
inline void watch(std::weak_ptr<Node> p) { (void)p; }
inline void reseat(std::shared_ptr<Node> &p) { p.reset(); }
inline std::optional<std::unique_ptr<Node>> maybe() { return std::nullopt; }
inline std::array<std::shared_ptr<Node>, 1> one() { return {}; }

// callbacks
inline std::string visit(const std::function<std::string(std::shared_ptr<Node>)> &f, int which)
{
  if (which == 0) return f(held);
  if (which == 1) return f(nullptr);
  return f(std::make_shared<Node>("foreign arg")); // not run: not backed by the count
}
inline std::string produce(const std::function<std::shared_ptr<Node>(const std::string &)> &f, const std::string &n)
{
  held = f(n);
  return held ? held->name + " backed " + (nfcasbind::count_backed(held) ? "yes" : "no") : "null";
}
inline int swap_ref(const std::function<nfcasbind::ref_ptr<Node>(nfcasbind::ref_ptr<Node>)> &f)
{
  nfcasbind::ref_ptr<Node> r = f(kept);
  kept = r;
  return kept ? kept->uses() : -1;
}
inline std::string with_raw(const std::function<std::string(Node *)> &f) { return f(held.get()); } // (the funcdef of `Node@`)
inline std::function<std::shared_ptr<Node>(std::shared_ptr<Node>)> twin()
{
  return [](std::shared_ptr<Node> p) { return p ? nfcasbind::make_shared<Node>(p->name + "'") : nullptr; };
}

// vectors
inline std::vector<std::shared_ptr<Node>> all_nodes()
{
  std::vector<std::shared_ptr<Node>> v{held, nullptr};
  for (auto &p : stock) v.push_back(p);
  return v;
}
inline void restock(const std::vector<std::shared_ptr<Node>> &v) { stock = v; }
inline std::vector<std::shared_ptr<Node>> mixed() { return {nfcasbind::make_shared<Node>("m1"), std::make_shared<Node>("m2")}; }
inline int count_kept(std::vector<nfcasbind::ref_ptr<Node>> v)
{
  int n = 0;
  for (auto &p : v) n += p ? p->uses() : 0;
  return n;
}
inline std::vector<nfcasbind::ref_ptr<Node>> refs_of(const std::vector<std::shared_ptr<Node>> &v)
{
  std::vector<nfcasbind::ref_ptr<Node>> r;
  for (auto &p : v) r.push_back(nfcasbind::ref_ptr<Node>(p.get()));
  return r;
}

// a counted type with smart pointer members, a factory taking one and methods
struct [[=nfcasbind::ref]] Shelf {
  inline static int live = 0;
  std::shared_ptr<Node> front;
  nfcasbind::ref_ptr<Node> back;
  std::vector<std::shared_ptr<Node>> items;
  std::unique_ptr<Node> owned; // left out
  Shelf(std::shared_ptr<Node> f) : front(std::move(f)) { live++; }
  ~Shelf() { live--; }
  void put(const std::shared_ptr<Node> &p) { items.push_back(p); }
  std::shared_ptr<const Node> first() const { return items.empty() ? nullptr : items.front(); }
  std::unique_ptr<Node> spawn(const std::string &n) const { return std::make_unique<Node>(n); }
  void spoil() { front = std::make_shared<Node>("spoiled"); } // the getter refuses it
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }

private:
  int refs = 1;
};

// a value type made of a ref_ptr
struct Label {
  nfcasbind::ref_ptr<Node> node;
  Label() = default;
  Label(nfcasbind::ref_ptr<Node> n) : node(std::move(n)) {}
  std::string text() const { return node ? "<" + node->name + ">" : "<>"; }
};

// a garbage collected type: ref_ptr fields (and a vector of them) are references the collector follows
struct [[=nfcasbind::gc]] Cell : nfcasbind::gc_counted {
  inline static int live = 0;
  nfcasbind::ref_ptr<Cell> next;
  std::vector<nfcasbind::ref_ptr<Cell>> links;
  Cell() { live++; }
  ~Cell() { live--; }
};
} // namespace sp

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }
static std::string exception_text()
{
  asIScriptContext *c = asGetActiveContext();
  return c && c->GetExceptionString() ? c->GetExceptionString() : "";
}
static int live_nodes() { return sp::Node::live; }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"AS(
string desc(const Node@ n) { return n is null ? "null" : n.name + "#" + n.uses(); }
void shared() {
  {
    Node@ a = Node("a");
    print("made " + desc(a));
    hold(a);
    print("held " + desc(a) + " backed " + backed(a) + " use_count " + held_use_count());
    Node@ b = held_node();
    print("held_node is a " + (b is a) + " " + desc(b));
    print("cref " + desc(held_cref()) + " name_of " + name_of(a) + " " + name_of(null) + " " + name_of(as_const(a)));
  }
  print("script dropped a: live " + live_nodes() + " held " + desc(held_node()));
  drop();
  print("host dropped a: live " + live_nodes());
  hold_ref(null);
  print("null held " + desc(held_node()) + " nothing " + desc(nothing()));
  Node@ c = make_counted("c");
  print("make_counted " + desc(c));
  hold(c);
  print("held c " + desc(c));
  @c = null;
  print("live " + live_nodes() + " held " + desc(held_node()));
  Node@ c2 = held_node();
  drop();
  print("host dropped c: " + desc(c2) + " live " + live_nodes());
  @c2 = null;
  print("script dropped c: live " + live_nodes());
  try {
    Node@ f = make_foreign("f");
    print("foreign " + desc(f));
  } catch {
    print("caught: " + exception_text());
  }
  Node@ h = share_host();
  print("share_host " + desc(h) + " live " + live_nodes());
}
void refs() {
  Node@ k = make_kept("k");
  print("make_kept " + desc(k));
  keep(k);
  print("kept " + desc(k) + " kept_node is k " + (kept_node() is k));
  @k = null;
  print("script dropped k: " + desc(kept_node()) + " live " + live_nodes());
  Node@ k2 = kept_node();
  unkeep();
  print("host dropped k: " + desc(k2));
  @k2 = null;
  print("live " + live_nodes());
  keep(null);
  print("kept null " + desc(kept_node()));
  Node@ u = fresh("u");
  print("fresh " + desc(u) + " no_fresh " + desc(no_fresh()));
  @u = null;
  print("live " + live_nodes());
}
string named(Node@ n) { return n is null ? "(none)" : n.name; }
Node@ maker(const string &in n) { return Node(n); }
void callbacks() {
  hold(Node("v"));
  print("visit " + visit(function(n) { return desc(n); }, 0) + " " + visit(named, 1));
  try {
    print("visit " + visit(named, 2));
  } catch {
    print("caught: " + exception_text());
  }
  print("produce " + produce(maker, "p") + " " + desc(held_node()));
  print("produce null " + produce(function(n) { return null; }, "x") + " live " + live_nodes());
  keep(Node("r"));
  print("swap_ref " + swap_ref(function(n) { return n; }) + " " + swap_ref(function(n) { return Node(n.name + "2"); }) + " " + desc(kept_node()));
  unkeep();
  hold(Node("w"));
  print("with_raw " + with_raw(named));
  Node@ t = twin()(held_node());
  print("twin " + desc(t) + " " + desc(twin()(null)));
  drop();
  print("live " + live_nodes() + " (t)");
}
void arrays() {
  hold(Node("x"));
  restock({Node("s1"), null, Node("s2")});
  array<Node@>@ all = all_nodes();
  string s;
  for (uint i = 0; i < all.length(); i++) s += " " + desc(all[i]);
  print("all_nodes" + s);
  print("count_kept " + count_kept(all) + " refs_of " + refs_of(all).length() + " " + desc(refs_of(all)[0]));
  @all = null;
  restock({});
  drop();
  print("live " + live_nodes());
  try {
    array<Node@>@ m = mixed();
    print("mixed " + m.length());
  } catch {
    print("caught: " + exception_text());
  }
  print("live " + live_nodes());
}
void members() {
  Node@ n = Node("front");
  Shelf@ s = Shelf(n);
  print("shelf front " + desc(s.front) + " back " + desc(s.back));
  @s.back = Node("back");
  s.put(Node("i1"));
  s.put(null);
  print("back " + desc(s.back) + " items " + s.items.length() + " first " + desc(s.first()));
  s.items = {Node("i2")};
  print("items " + desc(s.items[0]) + " spawn " + desc(s.spawn("sp")));
  @s.front = null;
  print("front " + desc(s.front) + " n " + desc(n));
  s.spoil();
  try {
    print("spoiled " + desc(s.front));
  } catch {
    print("caught: " + exception_text());
  }
  Label l(Node("lab"));
  Label l2;
  print("label " + l.text() + " " + l2.text());
  @s = null;
  print("live " + live_nodes() + " (n)");
}
void cells() {
  Cell a, b;
  @a.next = b;
  @b.next = a;
  a.links = {a, b};
}
)AS";

static int run(asIScriptModule *mod, const char *decl)
{
  asIScriptContext *ctx = mod->GetEngine()->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl(decl));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) std::printf("execute %s: %d %s\n", decl, r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
  ctx->Release();
  return r;
}

static bool has_function(asIScriptEngine *e, const char *name)
{
  for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++)
    if (std::string(e->GetGlobalFunctionByIndex(i)->GetName()) == name) return true;
  return false;
}

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print)));
  e->RegisterGlobalFunction("string exception_text()", NFCASBIND_FN(cdecl_, (&exception_text)));
  e->RegisterGlobalFunction("int live_nodes()", NFCASBIND_FN(cdecl_, (&live_nodes)));

  int failed = nfcasbind::bind_namespace<^^sp>(e);
  std::printf("registration failures: %d\n", failed);
  asIScriptFunction *f = e->GetGlobalFunctionByDecl("Node@ held_node()");
  asITypeInfo *shelf = e->GetTypeInfoByName("Shelf");
  bool owned = false;
  for (asUINT i = 0; shelf && i < shelf->GetMethodCount(); i++)
    owned |= std::string(shelf->GetMethodByIndex(i)->GetName()) == "get_owned";
  std::printf("held_node: %s, sink: %s, held property: %s, Shelf owned: %s\n", f ? f->GetDeclaration() : "missing",
              has_function(e, "sink") ? "yes" : "no", e->GetGlobalPropertyIndexByName("held") >= 0 ? "yes" : "no", owned ? "yes" : "no");
  std::printf("watch: %s, reseat: %s, maybe: %s, one: %s\n", has_function(e, "watch") ? "yes" : "no", has_function(e, "reseat") ? "yes" : "no",
              has_function(e, "maybe") ? "yes" : "no", has_function(e, "one") ? "yes" : "no");
  std::printf("funcdefs:");
  for (asUINT i = 0; i < e->GetFuncdefCount(); i++)
    if (std::string(e->GetFuncdefByIndex(i)->GetName()).starts_with("fn_")) // (nfcasbind's, not the array add-on's)
      std::printf(" %s", e->GetFuncdefByIndex(i)->GetFuncdefSignature()->GetDeclaration());
  std::printf("\n");

  asIScriptModule *mod = e->GetModule("smartptrs", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("smartptrs", script);
  if (mod->Build() < 0) {
    std::puts("build failed");
    return 1;
  }
  int bad = 0;
  sp::host_node = new sp::Node("host");
  bad += run(mod, "void shared()") != asEXECUTION_FINISHED;
  std::printf("host: after shared(): live %d, host node uses %d\n", sp::Node::live, sp::host_node->uses());
  sp::host_node->release();
  sp::host_node = nullptr;
  bad += run(mod, "void refs()") != asEXECUTION_FINISHED;
  bad += run(mod, "void callbacks()") != asEXECUTION_FINISHED;
  std::printf("host: after callbacks(): live %d\n", sp::Node::live);
  bad += run(mod, "void arrays()") != asEXECUTION_FINISHED;
  bad += run(mod, "void members()") != asEXECUTION_FINISHED;
  std::printf("host: after members(): live %d shelves %d\n", sp::Node::live, sp::Shelf::live);
  bad += run(mod, "void cells()") != asEXECUTION_FINISHED;
  std::printf("host: cells after cells(): %d\n", sp::Cell::live);
  e->GarbageCollect(asGC_FULL_CYCLE);
  std::printf("host: cells after a full cycle: %d\n", sp::Cell::live);

  // the host's pointers outliving the module: the objects stay until the host lets them go
  {
    asIScriptModule *m2 = e->GetModule("late", asGM_ALWAYS_CREATE);
    m2->AddScriptSection("late", "void f() { hold(Node('late')); keep(Node('later')); }");
    m2->Build();
    bad += run(m2, "void f()") != asEXECUTION_FINISHED;
    m2->Discard();
  }
  mod->Discard();
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: live %d held %s kept %s\n", sp::Node::live, sp::held ? sp::held->name.c_str() : "null",
              sp::kept ? sp::kept->name.c_str() : "null");
  sp::held.reset();
  sp::kept.reset();
  std::printf("host: in the end: nodes %d shelves %d cells %d\n", sp::Node::live, sp::Shelf::live, sp::Cell::live);
  bool ok = failed == 0 && bad == 0 && sp::Node::live == 0 && sp::Shelf::live == 0 && sp::Cell::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
