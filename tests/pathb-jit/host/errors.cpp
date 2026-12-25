// What pathb_jit_link refuses, and its messages: UNIT:LINE: ...; a context that failed is freed, others go on.
#include <cstring>
#include "host.h"

#define F(body) "function w $f(w %x, l %p) {\n@start\n" body "}\n"
static const struct {
  const char *il, *msg;
} bad[] = {
    // the text
    {"\n\nfunktion $f() {\n", "bad:3: data, type or function expected"},
    {"data $x = { b \"abc", "unterminated string"},
    {"export type :t = { w }", "only data and functions have linkage"},
    {"section \"a\" section \"b\" data $x = { w 1 }", "only one section allowed"},
    {"type :t = { 16 }", "dark types need alignment"},
    {"data $x = {", "bad:1: "},
    {"function $f() {\n@start\n", "bad:"},
    {"function $f() {\n@start\n\tret", "bad:3: "},
    {"function :u $f() {\n@start\n\tret\n}\n", "bad:1: "},
    // in the last of some functions, whose line it is
    {F("\tret %x\n") F("\tret %x\n") F("\t%y =w nothing %x\n\tret %y\n"), "bad:11: "},
    {F("\tjmp @a\n"), "@a"},
    {F("\t%y =w add %none, 1\n\tret %y\n"), "none"},
    // what no unit and no library has
    {F("\t%y =w call $no_such_function()\n\tret %y\n"), "undefined symbol no_such_function"},
    {"data $x = { l $no_such_data }", "undefined symbol no_such_data"},
};

int main() {
  Checks check;
  for (auto &b : bad) {
    PathbJit *j = pathb_jit_new();
    bool refused = pathb_jit_add_il(j, "bad", b.il, strlen(b.il)) || pathb_jit_link(j);
    std::string e = refused ? pathb_jit_error(j) : "(taken)";
    check(refused && e.find(b.msg) != std::string::npos, e.c_str());
    pathb_jit_free(j);
  }
  // Two units with a local function of the same name, an empty one, no end of line at the end, and a text with no 0 behind it.
#if defined PATHB_JIT_MACHO
#define SECTION "section \"__DATA,__x\""
#else
#define SECTION "section \".x\" \"aw\""
#endif
  static const char last[] = SECTION " data $\"a b\" = align 16 { w 1 2, b \"q\\\"\" 0, z 3, l $f + 4 }\n"
                             "function w $f() {\n@start\n\tret 5\n}\n"
                             "export\nfunction w $last() {\n@start # a comment\n\t%x =w loadsw $\"a b\"\n\t%y =w call $f()\n\t%x =w add %x, %y\n\tret %x\n}# the end";
  static const char first[] = "function w $f() {\n@start\n\tret 7\n}\nexport function w $first() {\n@start\n\t%y =w call $f()\n\tret %y\n}\n";
  char *t = (char *)malloc(sizeof last - 1);
  memcpy(t, last, sizeof last - 1);
  PathbJit *j = pathb_jit_new();
  bool ok = !pathb_jit_add_il(j, "first", first, strlen(first)) && !pathb_jit_add_il(j, "empty", "", 0) && !pathb_jit_add_il(j, "last", t, sizeof last - 1) &&
            !pathb_jit_link(j);
  free(t);
  check(ok, ok ? "three units" : pathb_jit_error(j));
  if (ok) check(sym<int()>(j, "first")() == 7 && sym<int()>(j, "last")() == 6, "each unit has its local function");
  check(!pathb_jit_sym(j, "none"), "a name that no unit has");
  pathb_jit_free(j);
  return check.failed != 0;
}
