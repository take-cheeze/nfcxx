// Hot-code lowering: tools/nfcast-py-lower generates C++ for tests/nfcast-py/hot.py; this test runs
// the generated entry points through StateImpl::call_frame and checks the results against the
// interpreter's own calls. The lowered code is the precompiled tier's first slice: no calls, yields
// or exception regions, so it never suspends.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "nfcast_py_impl.hpp"

using namespace nfcast::py;

static int failures = 0;

static std::string repr_of(StateImpl* I, Value v) {
  std::string out;
  I->repr(v, out);
  return out;
}

static void check(State& S, const char* name, const std::vector<Value>& args) {
  StateImpl* I = S.I;
  Value gv = I->dict_get_str(I->globals, I->intern(name));
  if (gv.is_null() || !is_kind(gv, K_FUNC)) {
    fprintf(stderr, "FAIL %s: not a function in the globals\n", name);
    failures++;
    return;
  }
  Func* fn = static_cast<Func*>(gv.o);
  Result r = S.call(gv, args);
  if (!r.ok()) {
    fprintf(stderr, "FAIL %s: interpreter call failed: %s\n", name, r.message.c_str());
    failures++;
    return;
  }
  Frame* f = I->call_frame(fn, args);
  if (nfcast_py_lowered(I, f) != ST_OK) {
    fprintf(stderr, "FAIL %s: lowered entry returned an error\n", name);
    failures++;
    return;
  }
  if (repr_of(I, I->lowered_result) != repr_of(I, r.value)) {
    fprintf(stderr, "FAIL %s: lowered %s, interpreter %s\n", name, repr_of(I, I->lowered_result).c_str(),
            repr_of(I, r.value).c_str());
    failures++;
  }
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s SOURCE.py\n", argv[0]);
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    fprintf(stderr, "cannot read %s\n", argv[1]);
    return 1;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  State S;
  Result r = S.exec(ss.str(), argv[1]);
  if (!r.ok()) {
    fprintf(stderr, "source did not run: %s\n", r.message.c_str());
    return 1;
  }
  check(S, "sum_range", {Value::integer(10)});
  check(S, "sum_range", {Value::integer(0)});
  check(S, "sum_range", {Value::integer(1000)});
  List* xs = S.I->new_list();
  xs->v = {Value::number(1.5), Value::number(2.5), Value::number(-1.0)};
  check(S, "total", {vobj(xs)});
  check(S, "pick", {Value::integer(3), Value::integer(7)});
  check(S, "pick", {Value::integer(9), Value::integer(7)});
  check(S, "pair", {Value::integer(1), Value::integer(2)});
  // not_hot calls len(): no lowered form, so the dispatcher must refuse it
  Value gv = S.I->dict_get_str(S.I->globals, S.I->intern("not_hot"));
  if (!gv.is_null() && is_kind(gv, K_FUNC)) {
    Frame* f = S.I->call_frame(static_cast<Func*>(gv.o), {Value::integer(1)});
    if (nfcast_py_lowered(S.I, f) == ST_OK) {
      fprintf(stderr, "FAIL not_hot: lowered form should not exist\n");
      failures++;
    }
  }
  if (failures) {
    fprintf(stderr, "%d lowered check(s) failed\n", failures);
    return 1;
  }
  printf("ok   nfcast-py lowered code objects match the interpreter\n");
  return 0;
}
