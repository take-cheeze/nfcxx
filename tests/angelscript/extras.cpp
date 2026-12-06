// nfcasbind (lib/asbind) with the conversions it generates wrappers for, against the real AngelScript engine: const char * and
// std::string_view as the script's string, std::vector<T> as the array add-on's array<T> (in, out through a non-const
// reference, and returned), postfix ++/--, conversion operators (opImplConv, opConv), opCmp from < alone, and a class declared
// in a class. tests/angelscript/run.sh builds it like game.cpp and compares the output with extras.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace extras {
struct Inventory {
  std::vector<std::string> items; // the property accessors get_items / set_items (copies), and the methods

  struct Slot {                   // Inventory::Slot in the script
    int index = 0;
    std::string label;
    bool operator<(const Slot &o) const { return index < o.index; } // opCmp from < alone
  };

  void add(const char *name) { items.push_back(name); }
  void add_all(const std::vector<std::string> &names) { items.insert(items.end(), names.begin(), names.end()); }
  std::vector<std::string> list() const { return items; }
  std::string_view first() const { return items.empty() ? std::string_view() : std::string_view(items[0]); }
  int count_prefix(std::string_view p) const
  {
    return (int)std::count_if(items.begin(), items.end(), [&](const std::string &s) { return s.starts_with(p); });
  }
  void lengths(std::vector<int> &out) const // a non-const reference: array<int> &inout, written back
  {
    out.clear();
    for (const auto &s : items) out.push_back((int)s.size());
    std::sort(out.begin(), out.end());
  }
  Slot slot(int i) const { return {i, items.at(i)}; }
};

std::vector<int> range(int n)
{
  std::vector<int> v;
  for (int i = 1; i <= n; i++) v.push_back(i);
  return v;
}
int sum(const std::vector<int> &v)
{
  int s = 0;
  for (int x : v) s += x;
  return s;
}
const char *greeting() { return "hello"; }

struct Counter {
  int n = 0;
  Counter &operator++() { n++; return *this; }
  Counter operator++(int) { Counter c = *this; n++; return c; } // opPostInc
  Counter operator--(int) { Counter c = *this; n--; return c; } // opPostDec
  operator int() const { return n; }                            // opImplConv
  explicit operator bool() const { return n != 0; }             // opConv: bool(c)
};
} // namespace extras

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
void main() {
  Inventory inv;
  inv.add("sword");
  array<string> more = {"shield", "bow"};
  inv.add_all(more);
  array<string>@ l = inv.list();
  print("items: " + l.length() + " last=" + l[2] + " first=" + inv.first() + " b*=" + inv.count_prefix("b"));
  array<int> lens = {99};
  inv.lengths(lens);
  print("lengths: " + lens.length() + " " + lens[0] + "," + lens[1] + "," + lens[2]);
  array<int>@ r = range(4);
  print("range sum: " + sum(r) + " greeting: " + greeting());
  Inventory::Slot a = inv.slot(0), b = inv.slot(2);
  print("slot: " + b.label + " " + (a < b) + " " + (b > a) + " " + (a <= a));
  Counter c;
  c++;
  c++;
  ++c;
  Counter old = c--;
  int k = c;
  print("counter: " + k + " old=" + int(old) + " nonzero=" + bool(c) + " zero=" + bool(Counter()));
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^extras>(e);
  std::printf("registration failures: %d\n", failed);

  asIScriptModule *mod = e->GetModule("extras", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("extras", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }

  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) {
    std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
    return 1;
  }
  ctx->Release();
  e->ShutDownAndRelease();
  std::puts(failed == 0 ? "OK" : "MISMATCH");
  return failed == 0 ? 0 : 1;
}
