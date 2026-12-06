// nfcasbind (lib/asbind) with garbage collected types, against the real AngelScript engine: a class annotated
// [[=nfcasbind::gc]] is asOBJ_GC, its counting and the collector's flag come from nfcasbind::gc_counted (Node) or from the
// class's own functions (Pair, which also enumerates a reference by hand), and the references it holds (a pointer to a
// counted type, a std::vector of them, in a base too) are given to the collector and released by it through reflection.
// The script makes cycles (two nodes, a node and itself, a parent and its children, a pair holding a node) and drops its
// handles: the objects stay alive until the engine's collector frees them. tests/angelscript/run.sh builds it like
// game.cpp and compares the output with cycles.expected.txt.
#include "nfcasbind.hpp"

#include <scriptstdstring.h>

#include <cstdio>
#include <string>
#include <vector>

namespace graph {
struct [[=nfcasbind::gc]] Node : nfcasbind::gc_counted {
  inline static int live = 0;
  std::string name;
  Node(const std::string &n) : name(n) { live++; }
  ~Node() override
  {
    live--;
    if (next) next->release();
    for (Node *k : kids) k->release();
  }
  void link(Node *n) // the script's Node@+: counted here when kept
  {
    if (n) n->add_ref();
    if (next) next->release();
    next = n;
  }
  void adopt(Node *k)
  {
    k->add_ref();
    kids.push_back(k);
  }
  Node *following() const { return next; }
  int children() const { return (int)kids.size(); }

private:
  Node *next = nullptr;      // found by reflection, private as it is
  std::vector<Node *> kids;
};

// a derived collected type: the references of its base and its own
struct [[=nfcasbind::gc]] Tree : Node {
  Node *root = nullptr;
  Tree(const std::string &n) : Node(n) {}
  ~Tree() override { if (root) root->release(); }
  void plant(Node *r)
  {
    if (r) r->add_ref();
    if (root) root->release();
    root = r;
  }
};

// its own counting and flag, and one reference it reports itself (enum_refs, release_refs)
struct [[=nfcasbind::gc]] Pair {
  inline static int live = 0;
  Pair() { live++; }
  ~Pair()
  {
    live--;
    if (held) held->release();
  }
  void add_ref() { flag = false; refs++; }
  void release() { flag = false; if (--refs == 0) delete this; }
  int ref_count() const { return refs; }
  void set_gc_flag() { flag = true; }
  bool gc_flag() const { return flag; }
  void enum_refs(asIScriptEngine *e) { if (held) e->GCEnumCallback(held); }
  void release_refs(asIScriptEngine *)
  {
    if (held) held->release();
    held = nullptr;
  }
  void hold(Node *n)
  {
    if (n) n->add_ref();
    if (held) held->release();
    held = n;
  }
  int holding() const { return held ? 1 : 0; }

private:
  int refs = 1;
  bool flag = false;
  Node *held = nullptr;      // a plain pointer to a counted type would be found too; this one is reported by hand
  void *opaque = nullptr;    // not a reference the collector follows
};

int live_nodes() { return Node::live; }
} // namespace graph

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
void make_garbage() {
  Node a("a"), b("b");          // handles (a reference type's variable is a handle)
  a.link(b);
  b.link(a);                    // a <-> b
  Node self("self");
  self.link(self);              // self -> self
  Node parent("parent");
  for (int i = 0; i < 3; i++) {
    Node kid("kid" + i);
    kid.link(parent);           // each child back to its parent
    parent.adopt(kid);
  }
  Tree t("tree");
  Node r("root");
  t.plant(r);
  r.link(t);                    // tree -> root -> tree, through the derived class's field
  Pair p;
  Node q("held");
  p.hold(q);
  q.link(q);
  print("made: " + live_nodes() + " nodes, " + a.following().name + " follows a, parent has " + parent.children() +
        ", pair holds " + p.holding());
}
void main() {
  make_garbage();
  print("dropped: " + live_nodes() + " nodes still alive");
  Node keep("keep");
  keep.link(Node("other"));
  @kept = keep;
}
Node@ kept;
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^graph>(e);
  std::printf("registration failures: %d\n", failed);
  asITypeInfo *node = e->GetTypeInfoByName("Node");
  std::printf("Node is garbage collected: %s\n", node && (node->GetFlags() & asOBJ_GC) ? "yes" : "no");

  asIScriptModule *mod = e->GetModule("cycles", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("cycles", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }
  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
  ctx->Release();

  e->GarbageCollect(asGC_FULL_CYCLE);
  // the cycles are gone; "keep" (a global handle) and "other" (which it links) remain
  std::printf("host: after a full cycle: nodes=%d pairs=%d\n", graph::Node::live, graph::Pair::live);
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: nodes=%d pairs=%d\n", graph::Node::live, graph::Pair::live);
  bool ok = failed == 0 && r == asEXECUTION_FINISHED && graph::Node::live == 0 && graph::Pair::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
