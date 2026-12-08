// nfcasbind (lib/asbind) with smart pointers in more places, against the real AngelScript engine:
// - user intrusive pointer types: class templates annotated [[=nfcasbind::intrusive_ptr]] (counted<T>, counting through the
//   object's own AddRef()/Release(), without an adopting constructor; owned<T>, with one) mapped as nfcasbind::ref_ptr is, the
//   handle `Node@`: parameters (null an empty pointer), results, data members, callbacks, arrays, a garbage collected type's
//   fields the collector follows (a cycle collected); one that does not keep the protocol (no get()) left out;
// - namespace variables of smart pointer types as global property accessors (`@current = Node("c")`, `current.name`), a
//   const one read only, a shared_ptr variable not backed by its object's count refused when read;
// - std::optional of a shared_ptr, ref_ptr or intrusive pointer as a nullable `Node@` (nullopt and an empty pointer both
//   null; null in is nullopt): parameters, results, a data member, a namespace variable, callbacks;
// - smart pointers (and optionals of them) in a script interface's methods, a script class implementing it, called by the
//   host through its proxy (a shared_ptr not backed by the count refused: the method not run, a script exception);
// - script template instances with handle and const subtypes (`Slot<Node@>` of Slot<ref_ptr<Node>>, `Slot<const Node@>`,
//   `Fixed<const int>`); a second instance with the same spelling (Slot<shared_ptr<Node>>) left out;
// - per-object counts and deletions said by the destructor, every count 0 in the end.
// tests/angelscript/run.sh builds it like game.cpp and compares the output with smartptrs2.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sp2 {
// a user's intrusive pointer: counts through the object's own AddRef()/Release(); no adopting constructor
template <class T> class [[=nfcasbind::intrusive_ptr]] counted {
public:
  counted() = default;
  counted(T *q) : p(q)
  {
    if (p) p->AddRef();
  }
  counted(const counted &o) : counted(o.p) {}
  counted &operator=(const counted &o)
  {
    counted t(o);
    std::swap(p, t.p);
    return *this;
  }
  ~counted()
  {
    if (p) p->Release();
  }
  T *get() const { return p; }
  T *operator->() const { return p; }

private:
  T *p = nullptr;
};

// another, with an adopting constructor (nfcasbind::adopt_t) and moves
template <class T> class [[=nfcasbind::intrusive_ptr]] owned {
public:
  owned() = default;
  explicit owned(T *q) : p(q)
  {
    if (p) p->AddRef();
  }
  owned(T *q, nfcasbind::adopt_t) : p(q) {}
  owned(const owned &o) : owned(o.p) {}
  owned(owned &&o) noexcept : p(std::exchange(o.p, nullptr)) {}
  owned &operator=(owned o)
  {
    std::swap(p, o.p);
    return *this;
  }
  ~owned()
  {
    if (p) p->Release();
  }
  T *get() const { return p; }

private:
  T *p = nullptr;
};

// annotated, but without the protocol (no get()): not a smart pointer, what uses it left out
template <class T> class [[=nfcasbind::intrusive_ptr]] loose {
public:
  T *ptr = nullptr;
};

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
  void AddRef() { refs++; }
  void Release()
  {
    if (--refs == 0) delete this;
  }
  int uses() const { return refs; }

private:
  int refs = 1;
};

// intrusive pointers: parameters, results, null
inline counted<Node> keep;
inline std::string name_of(counted<Node> p) { return p.get() ? p->name : "null"; }
inline void hold(const counted<Node> &p) { keep = p; }
inline counted<Node> kept() { return keep; }
inline counted<Node> make_counted(const std::string &n)
{
  counted<Node> p(new Node(n)); // (counted twice: by its constructor and by the pointer)
  p->Release();
  return p;
}
inline int uses_of(owned<Node> p) { return p.get() ? p.get()->uses() : 0; }
inline owned<Node> make_owned(const std::string &n) { return owned<Node>(new Node(n), nfcasbind::adopt); }
inline void take_loose(loose<Node> p) { (void)p; } // (left out)
// arrays of them
inline std::vector<counted<Node>> pair_of(const counted<Node> &a) { return {a, nullptr, a}; }
inline int total_uses(const std::vector<owned<Node>> &v)
{
  int n = 0;
  for (auto &p : v) n += p.get() ? p.get()->uses() : 0;
  return n;
}
// callbacks
inline std::string visit(const std::function<std::string(counted<Node>)> &f) { return f(keep) + " " + f(nullptr); }
inline int produce(const std::function<owned<Node>(const std::string &)> &f)
{
  owned<Node> p = f("produced");
  int u = p.get() ? p.get()->uses() : -1;
  keep = p.get();
  return u;
}

// namespace variables
inline std::shared_ptr<Node> current;
inline nfcasbind::ref_ptr<Node> pinned;
inline counted<Node> mine;
inline const nfcasbind::ref_ptr<Node> nobody; // (read only)
inline std::optional<std::shared_ptr<Node>> maybe_current;
inline std::unique_ptr<Node> solo; // (left out)
inline void spoil() { current = std::make_shared<Node>("foreign"); }
inline std::string host_view()
{
  auto d = [](Node *p) { return p ? p->name + "#" + std::to_string(p->uses()) : std::string("null"); };
  return "current " + d(current.get()) + " pinned " + d(pinned.get()) + " mine " + d(mine.get()) + " maybe " +
         (maybe_current ? d(maybe_current->get()) : std::string("nullopt"));
}

// optionals of smart pointers: a nullable handle
inline std::string opt_desc(std::optional<std::shared_ptr<Node>> o) { return !o ? "nullopt" : *o ? (*o)->name : "empty"; }
inline std::string opt_cref(const std::optional<counted<Node>> &o) { return !o ? "nullopt" : o->get() ? o->get()->name : "empty"; }
inline std::optional<nfcasbind::ref_ptr<Node>> opt_ref(int which)
{
  if (which == 0) return std::nullopt;
  if (which == 1) return nfcasbind::ref_ptr<Node>();
  return nfcasbind::make_ref<Node>("opt");
}
inline std::optional<std::shared_ptr<Node>> opt_foreign() { return std::make_shared<Node>("opt foreign"); }
inline std::string opt_callback(const std::function<std::optional<std::shared_ptr<Node>>(std::optional<nfcasbind::ref_ptr<Node>>)> &f)
{
  std::string s;
  for (int w = 0; w < 3; w++) {
    auto r = f(opt_ref(w));
    s += (w ? " " : "") + opt_desc(r);
  }
  return s;
}

// a value type with optional and intrusive members
struct Holder {
  std::optional<std::shared_ptr<Node>> slot;
  counted<Node> link;
  owned<Node> extra;
  std::string text() const { return opt_desc(slot) + "/" + name_of(link) + "/" + (extra.get() ? extra.get()->name : "null"); }
};

// a script interface with smart pointers in its methods
struct [[=nfcasbind::script_interface]] Chooser {
  virtual ~Chooser() = default;
  virtual std::shared_ptr<Node> choose(std::shared_ptr<Node> a, const nfcasbind::ref_ptr<Node> &b) = 0;
  virtual std::optional<counted<Node>> wrap(std::optional<std::shared_ptr<Node>> o) = 0;
  virtual std::string label(const owned<Node> &n) = 0;
};
struct ChooserProxy : nfcasbind::script_proxy<Chooser> {
  using script_proxy::script_proxy;
  std::shared_ptr<Node> choose(std::shared_ptr<Node> a, const nfcasbind::ref_ptr<Node> &b) override { return call<^^Chooser::choose>(a, b); }
  std::optional<counted<Node>> wrap(std::optional<std::shared_ptr<Node>> o) override { return call<^^Chooser::wrap>(o); }
  std::string label(const owned<Node> &n) override { return call<^^Chooser::label>(n); }
};
inline std::string ask(Chooser *c, int which)
{
  if (which == 0) {
    auto a = nfcasbind::make_shared<Node>("ca");
    auto r = c->choose(a, nfcasbind::make_ref<Node>("cb"));
    return (r ? r->name + "#" + std::to_string(r->uses()) + " backed " + (nfcasbind::count_backed(r) ? "yes" : "no") : "null");
  }
  if (which == 1) {
    auto r = c->choose(nullptr, nullptr);
    return r ? r->name : "null";
  }
  if (which == 2) {
    auto r = c->choose(std::make_shared<Node>("cforeign"), nullptr); // refused: the method is not run
    return r ? r->name : "null";
  }
  if (which == 3) {
    auto w0 = c->wrap(std::nullopt), w1 = c->wrap(nfcasbind::make_shared<Node>("w"));
    return opt_cref(w0) + " " + opt_cref(w1) + " " + c->label(make_owned("l"));
  }
  return "";
}

// script template instances with handle and const subtypes
template <class T> struct [[=nfcasbind::script_template]] Slot {
  T value{};
  Slot() = default;
  T get() const { return value; }
  void set(T v) { value = std::move(v); }
  bool empty() const { return !value; }
};
using RefSlot = Slot<nfcasbind::ref_ptr<Node>>;   // Slot<Node@>
using SharedSlot = Slot<std::shared_ptr<Node>>;   // Slot<Node@> too: left out (the spelling is RefSlot's)
using ConstSlot = Slot<const Node *>;             // Slot<const Node@> (the pointer uncounted, as a T * is)
template <class T> struct [[=nfcasbind::script_template]] Fixed {
  T value;
  Fixed() : value() {}
  explicit Fixed(T v) : value(v) {}
  Fixed(const Fixed &) = default;
  T get() const { return value; }
};
using ConstInt = Fixed<const int>; // Fixed<const int>
inline Fixed<const int> seven() { return Fixed<const int>(7); }
inline std::string slot_text(const Slot<nfcasbind::ref_ptr<Node>> &s) { return s.value ? s.value->name : "empty"; }
inline int shared_slot(const Slot<std::shared_ptr<Node>> &s) { return s.empty(); } // (left out: SharedSlot is not bound)
inline Node *host_node = nullptr;
inline Slot<const Node *> host_slot()
{
  Slot<const Node *> s;
  s.value = host_node;
  return s;
}

// a garbage collected type whose intrusive pointer fields the collector follows
struct [[=nfcasbind::gc]] Cell : nfcasbind::gc_counted {
  inline static int live = 0;
  counted<Cell> next;
  std::vector<owned<Cell>> links;
  Cell() { live++; }
  ~Cell() { live--; }
  void AddRef() { add_ref(); }
  void Release() { release(); }
};
} // namespace sp2

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }
static std::string exception_text()
{
  asIScriptContext *c = asGetActiveContext();
  return c && c->GetExceptionString() ? c->GetExceptionString() : "";
}
static int live_nodes() { return sp2::Node::live; }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"AS(
string desc(const Node@ n) { return n is null ? "null" : n.name + "#" + n.uses(); }
void intrusive() {
  Node@ a = Node("a");
  hold(a);
  print("held " + desc(a) + " kept is a " + (kept() is a) + " name_of " + name_of(a) + " " + name_of(null));
  @a = null;
  print("script dropped a: " + desc(kept()) + " live " + live_nodes());
  hold(null);
  print("host dropped a: live " + live_nodes());
  Node@ c = make_counted("c");
  print("make_counted " + desc(c) + " uses_of " + uses_of(c) + " " + uses_of(null));
  Node@ o = make_owned("o");
  print("make_owned " + desc(o));
  array<Node@>@ p = pair_of(c);
  print("pair_of " + p.length() + " " + desc(p[0]) + " " + desc(p[1]) + " total_uses " + total_uses(p));
  @p = null;
  hold(c);
  print("visit " + visit(function(n) { return desc(n); }));
  print("produce " + produce(function(n) { return Node(n); }) + " " + desc(kept()));
  hold(null);
  @c = null;
  @o = null;
  print("live " + live_nodes());
}
void variables() {
  print("start: " + host_view() + " nobody " + desc(nobody));
  @current = Node("cur");
  @pinned = current;
  @mine = Node("mine");
  @maybe_current = mine;
  print("set: " + host_view());
  print("read " + desc(current) + " " + current.name + " " + (pinned is current) + " " + desc(maybe_current));
  @current = null;
  @maybe_current = null;
  print("cleared: " + host_view());
  spoil();
  try {
    print("spoiled " + desc(current));
  } catch {
    print("caught: " + exception_text());
  }
  @current = null;
  @pinned = null;
  @mine = null;
  print("live " + live_nodes());
}
void optionals() {
  Node@ n = Node("n");
  print("opt_desc " + opt_desc(n) + " " + opt_desc(null) + " opt_cref " + opt_cref(n) + " " + opt_cref(null));
  print("opt_ref " + desc(opt_ref(0)) + " " + desc(opt_ref(1)) + " " + desc(opt_ref(2)));
  try {
    print("opt_foreign " + desc(opt_foreign()));
  } catch {
    print("caught: " + exception_text());
  }
  print("opt_callback " + opt_callback(function(r) { return r is null ? Node("made") : r; }));
  Holder h;
  print("holder " + h.text() + " " + desc(h.slot));
  @h.slot = n;
  @h.link = n;
  @h.extra = Node("x");
  print("holder " + h.text() + " " + desc(h.slot) + " " + desc(h.extra));
  Holder h2 = h;
  @h.slot = null;
  print("copy " + h2.text() + " " + h.text() + " " + desc(n));
  @n = null;
}
class Pick : Chooser {
  Node@ choose(Node@ a, Node@ b) { print("choose " + desc(a) + " " + desc(b)); return a is null ? b : a; }
  Node@ wrap(Node@ o) { return o is null ? Node("wrapped") : o; }
  string label(Node@ n) { return "label " + desc(n); }
}
void interfaces() {
  Pick p;
  print("ask " + ask(p, 0));
  print("ask " + ask(p, 1));
  try {
    print("ask " + ask(p, 2));
  } catch {
    print("caught: " + exception_text());
  }
  print("ask " + ask(p, 3));
  print("live " + live_nodes());
}
void templates() {
  Slot<Node@> s;
  print("slot " + s.empty() + " " + slot_text(s) + " " + desc(s.value));
  s.set(Node("s"));
  print("slot " + s.empty() + " " + slot_text(s) + " " + desc(s.get()));
  @s.value = Node("t");
  Slot<Node@> s2 = s;
  print("slot " + desc(s.value) + " copy " + desc(s2.get()));
  Slot<const Node@> h = host_slot();
  print("host_slot " + desc(h.get()));
  Fixed<const int> f = seven();
  print("fixed " + f.get());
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

static const char *declared(asIScriptEngine *e, const char *name)
{
  for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++)
    if (std::string(e->GetGlobalFunctionByIndex(i)->GetName()) == name) return e->GetGlobalFunctionByIndex(i)->GetDeclaration();
  return "missing";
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

  int failed = nfcasbind::bind_namespace<^^sp2>(e);
  std::printf("registration failures: %d\n", failed);
  for (const char *n : {"name_of", "make_owned", "take_loose", "get_current", "set_current", "get_mine", "get_nobody", "set_nobody",
                        "get_maybe_current", "get_solo", "opt_cref", "opt_ref", "slot_text", "shared_slot", "seven", "host_slot"})
    std::printf("%s: %s\n", n, declared(e, n));
  asITypeInfo *ch = e->GetTypeInfoByName("Chooser");
  for (asUINT i = 0; ch && i < ch->GetMethodCount(); i++) std::printf("Chooser: %s\n", ch->GetMethodByIndex(i)->GetDeclaration());
  asITypeInfo *holder = e->GetTypeInfoByName("Holder");
  for (asUINT i = 0; holder && i < holder->GetMethodCount(); i++)
    if (std::string(holder->GetMethodByIndex(i)->GetName()).starts_with("get_"))
      std::printf("Holder: %s\n", holder->GetMethodByIndex(i)->GetDeclaration());
  for (const char *t : {"Slot<Node@>", "Slot<const Node@>", "Fixed<const int>"}) {
    asITypeInfo *ti = e->GetTypeInfoByDecl(t);
    std::printf("%s: %s\n", t, ti ? (std::to_string(ti->GetMethodCount()) + " methods").c_str() : "missing");
  }

  asIScriptModule *mod = e->GetModule("smartptrs2", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("smartptrs2", script);
  if (mod->Build() < 0) {
    std::puts("build failed");
    return 1;
  }
  int bad = 0;
  bad += run(mod, "void intrusive()") != asEXECUTION_FINISHED;
  bad += run(mod, "void variables()") != asEXECUTION_FINISHED;
  std::printf("host: after variables(): %s, live %d\n", sp2::host_view().c_str(), sp2::Node::live);
  bad += run(mod, "void optionals()") != asEXECUTION_FINISHED;
  std::printf("host: after optionals(): live %d\n", sp2::Node::live);
  bad += run(mod, "void interfaces()") != asEXECUTION_FINISHED;
  sp2::host_node = new sp2::Node("host");
  bad += run(mod, "void templates()") != asEXECUTION_FINISHED;
  std::printf("host: after templates(): live %d, host node uses %d\n", sp2::Node::live, sp2::host_node->uses());
  sp2::host_node->Release();
  sp2::host_node = nullptr;
  bad += run(mod, "void cells()") != asEXECUTION_FINISHED;
  std::printf("host: cells after cells(): %d\n", sp2::Cell::live);
  e->GarbageCollect(asGC_FULL_CYCLE);
  std::printf("host: cells after a full cycle: %d\n", sp2::Cell::live);

  // a variable the script set, outliving the engine until the host lets it go
  {
    asIScriptModule *m2 = e->GetModule("late", asGM_ALWAYS_CREATE);
    m2->AddScriptSection("late", "void f() { @pinned = Node('late'); }");
    m2->Build();
    bad += run(m2, "void f()") != asEXECUTION_FINISHED;
    m2->Discard();
  }
  mod->Discard();
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: %s\n", sp2::host_view().c_str());
  sp2::pinned.reset();
  sp2::current.reset();
  std::printf("host: in the end: nodes %d cells %d\n", sp2::Node::live, sp2::Cell::live);
  bool ok = failed == 0 && bad == 0 && sp2::Node::live == 0 && sp2::Cell::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
