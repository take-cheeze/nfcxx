// nfcast-rb's World under the mruby API (tests/nfcast-rb/multi.sh): Ruby source loaded at run time as several modules of one
// runtime, through the calls nfcpoly's Ruby language makes (lib/poly/nfcpoly_rb.cpp). Checks:
//   - two loads sharing classes: the second calls the first's methods, reopens its class and subclasses it;
//   - methods defined from C++ (a Kernel function with an environment, a C data class) called from Ruby;
//   - Ruby called from C++ (mrb_funcall of program methods and of builtins; World::call);
//   - exceptions both ways: a Ruby raise caught in C++ (mrb_protect_error, World::call, a load's M->exc), a C++ raise
//     rescued in Ruby (its class and message), and a C++ raise out of a load as the same object;
//   - a syntax error, and a raise in a top level that leaves its earlier definitions defined.
//   world_test MRBC_COMMAND LOWER
#include <cstdio>
#include <cstring>
#include <string>

#include "mruby.h"
#include "nfcast_rb_mruby.hpp"

namespace {

int failures = 0;

void check(bool ok, const char* what) {
  std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

mrb_state* M = nullptr;
RClass* host_error = nullptr;

std::string str(mrb_value v) {
  if (!mrb_string_p(v)) return "<not a String>";
  return std::string(RSTRING_PTR(v), static_cast<std::size_t>(RSTRING_LEN(v)));
}

// the inspect of a value, through the runtime (a builtin called from C++)
std::string inspect(mrb_value v) { return str(mrb_funcall(M, v, "inspect", 0)); }

// a Kernel function with an environment: host_add(a, b) is a + b + the environment's offset
mrb_value host_add(mrb_state* mrb, mrb_value) {
  mrb_int a = 0, b = 0;
  mrb_get_args(mrb, "ii", &a, &b);
  return mrb_fixnum_value(a + b + mrb_integer(mrb_proc_cfunc_env_get(mrb, 0)));
}

// host_fail(msg): raises HostError (a C++ class < RuntimeError) with the message and @code = 42
mrb_value host_fail(mrb_state* mrb, mrb_value) {
  mrb_value msg = mrb_nil_value();
  mrb_get_args(mrb, "S", &msg);
  mrb_value exc = mrb_exc_new_str(mrb, host_error, msg);
  mrb_obj_iv_set(mrb, mrb_obj_ptr(exc), mrb_intern_cstr(mrb, "@code"), mrb_fixnum_value(42));
  mrb_exc_raise(mrb, exc);
  return mrb_nil_value();
}

// Box: a C data class as nfcpoly binds one (initialize stores the C++ object, get reads it)
struct BoxData {
  mrb_int v;
};
int box_freed = 0;
void box_free(mrb_state*, void* p) {
  ++box_freed;
  delete static_cast<BoxData*>(p);
}
const mrb_data_type box_type = {"Box", box_free};
mrb_value box_init(mrb_state* mrb, mrb_value self) {
  mrb_int v = 0;
  mrb_get_args(mrb, "i", &v);
  mrb_data_init(self, new BoxData{v}, &box_type);
  return self;
}
mrb_value box_get(mrb_state* mrb, mrb_value self) {
  BoxData* d = static_cast<BoxData*>(mrb_data_get_ptr(mrb, self, &box_type));
  return mrb_fixnum_value(d ? d->v : -1);
}

// Box#call(k): a native method named call, which a module's `x.call(...)` reaches (the runtime's mrbbc_call_any)
mrb_value box_call(mrb_state* mrb, mrb_value self) {
  mrb_int k = 0;
  mrb_get_args(mrb, "i", &k);
  BoxData* d = static_cast<BoxData*>(mrb_data_get_ptr(mrb, self, &box_type));
  return mrb_fixnum_value((d ? d->v : -1) * k);
}

struct CallJob {
  mrb_value self;
  const char* name;
  mrb_value arg;
};
mrb_value call_body(mrb_state* mrb, void* p) {
  CallJob* j = static_cast<CallJob*>(p);
  return mrb_funcall(mrb, j->self, j->name, 1, j->arg);
}

// a load: the value, or nil with M->exc set
mrb_value load(mrb_ccontext* cxt, const char* src) {
  mrb_value v = mrb_load_nstring_cxt(M, src, std::strlen(src), cxt);
  if (M->exc) {
    mrb_value e = mrb_obj_value(M->exc);
    std::printf("  (load error %s: %s)\n", mrb_obj_classname(M, e), str(mrb_funcall(M, e, "message", 0)).c_str());
  }
  return v;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: world_test MRBC_COMMAND LOWER\n");
    return 2;
  }
  nfcast_rb::PipelineCompiler compiler(argv[1], argv[2]);
  nfcast_rb::World world(&compiler);
  nfcast_rb::RunError err;
  if (!nfcast_rb::attach_mruby(&world, &err)) {
    std::printf("FAIL the prelude: %s: %s\n", err.kind.c_str(), err.message.c_str());
    return 1;
  }
  M = mrb_open();
  mrb_ccontext* cxt = mrb_ccontext_new(M);
  mrb_ccontext_filename(M, cxt, "snippet");

  // ---- definitions from C++, before any Ruby ----
  host_error = mrb_define_class(M, "HostError", mrb_exc_get(M, "RuntimeError"));
  mrb_value offset = mrb_fixnum_value(100);
  RProc* p = mrb_proc_new_cfunc_with_env(M, host_add, 1, &offset);
  mrb_method_t m;
  MRB_METHOD_FROM_PROC(m, p);
  mrb_define_method_raw(M, M->kernel_module, mrb_intern_cstr(M, "host_add"), m);
  mrb_define_method(M, M->kernel_module, "host_fail", host_fail, MRB_ARGS_REQ(1));
  RClass* box = mrb_define_class(M, "Box", M->object_class);
  MRB_SET_INSTANCE_TT(box, MRB_TT_CDATA);
  mrb_define_method(M, box, "initialize", box_init, MRB_ARGS_REQ(1));
  mrb_define_method(M, box, "get", box_get, MRB_ARGS_NONE());
  mrb_define_method(M, box, "call", box_call, MRB_ARGS_REQ(1));

  // ---- the first load: a class, a top-level method, a call of a C++ function ----
  mrb_value r = load(cxt,
                     "class Vec\n"
                     "  attr_reader :x, :y\n"
                     "  def initialize(x, y); @x = x; @y = y; end\n"
                     "  def +(o) = Vec.new(@x + o.x, @y + o.y)\n"
                     "  def to_s = \"(#{@x}, #{@y})\"\n"
                     "end\n"
                     "def twice(v) = v * 2\n"
                     "def via_host(a) = host_add(a, 1)\n"
                     "[twice(3), (Vec.new(1, 2) + Vec.new(3, 4)).to_s, via_host(2)]\n");
  check(M->exc == nullptr, "first load runs");
  check(inspect(r) == "[6, \"(4, 6)\", 103]", "first load's value (a C++ function with an environment from Ruby)");

  // ---- the second load: the first's methods, its class reopened and subclassed, the C++ classes ----
  r = load(cxt,
           "class Vec\n"
           "  def scale(k) = Vec.new(@x * k, @y * k)\n"
           "end\n"
           "class Vec3 < Vec\n"
           "  def initialize(x, y, z); super(x, y); @z = z; end\n"
           "  def to_s = \"(#{x}, #{y}, #{@z})\"\n"
           "  def norm2 = x * x + y * y + @z * @z\n"
           "end\n"
           "b = Box.new(5)\n"
           "[Vec.new(1, 2).scale(3).to_s, Vec3.new(1, 2, 3).to_s, Vec3.new(1, 2, 3).norm2, twice(5),\n"
           " via_host(10), b.get + 1, Vec3.new(1, 1, 1).is_a?(Vec), [1, 2].map { |e| twice(e) }]\n");
  check(M->exc == nullptr, "second load runs");
  check(inspect(r) == "[\"(3, 6)\", \"(1, 2, 3)\", 14, 10, 111, 6, true, [2, 4]]",
        "second load reopens, subclasses and calls the first's methods and C++'s");

  // ---- Ruby from C++ ----
  mrb_value main = mrb_top_self(M);
  r = mrb_funcall(M, main, "twice", 1, mrb_fixnum_value(21));
  check(mrb_integer(r) == 42, "mrb_funcall of a Ruby method");
  mrb_value v = mrb_funcall(M, mrb_obj_value(mrb_class_get(M, "Vec3")), "new", 3, mrb_fixnum_value(2),
                            mrb_fixnum_value(3), mrb_fixnum_value(4));
  check(mrb_integer(mrb_funcall(M, v, "norm2", 0)) == 29, "mrb_funcall of new and of a subclass's method");
  check(str(mrb_funcall(M, mrb_funcall(M, v, "scale", 1, mrb_fixnum_value(2)), "to_s", 0)) == "(4, 6)",
        "mrb_funcall of a reopened class's method");
  check(str(mrb_funcall(M, mrb_str_new_cstr(M, "abc"), "upcase", 0)) == "ABC", "mrb_funcall of a builtin");
  {
    MV ret{};
    nfcast_rb::RunError e;
    std::vector<MV> args{mrb_fixnum_value(4)};
    check(world.call(main, "twice", args, nullptr, &ret, &e) && mrb_integer(ret) == 8, "World::call");
  }

  // ---- exceptions: Ruby to C++ ----
  r = load(cxt,
           "class Oops < StandardError; end\n"
           "def boom(m) = raise(ArgumentError, m)\n"
           "def oops(m) = raise(Oops, m)\n"
           "nil\n");
  check(M->exc == nullptr, "third load runs");
  {
    CallJob j{main, "boom", mrb_str_new_cstr(M, "bad")};
    mrb_bool failed = false;
    mrb_value exc = mrb_protect_error(M, call_body, &j, &failed);
    check(failed && std::strcmp(mrb_obj_classname(M, exc), "ArgumentError") == 0 &&
              str(mrb_funcall(M, exc, "message", 0)) == "bad",
          "a Ruby raise caught in C++ (mrb_protect_error)");
    j = CallJob{main, "oops", mrb_str_new_cstr(M, "mine")};
    exc = mrb_protect_error(M, call_body, &j, &failed);
    check(failed && std::strcmp(mrb_obj_classname(M, exc), "Oops") == 0 &&
              mrb_obj_is_kind_of(M, exc, mrb_exc_get(M, "StandardError")),
          "a Ruby exception class's raise caught in C++");
    MV ret{};
    nfcast_rb::RunError e;
    std::vector<MV> args{mrb_str_new_cstr(M, "again")};
    check(!world.call(main, "boom", args, nullptr, &ret, &e) && e.kind == "ArgumentError" && e.message == "again",
          "a Ruby raise caught by World::call");
  }

  // ---- exceptions: C++ to Ruby ----
  r = load(cxt,
           "begin\n"
           "  host_fail('from C++')\n"
           "rescue HostError => e\n"
           "  \"rescued #{e.class}: #{e.message}\"\n"
           "end\n");
  check(M->exc == nullptr && str(r) == "rescued HostError: from C++", "a C++ raise rescued in Ruby");
  r = load(cxt,
           "begin\n"
           "  host_fail('as RuntimeError')\n"
           "rescue RuntimeError => e\n"
           "  e.message\n"
           "end\n");
  check(str(r) == "as RuntimeError", "a C++ raise rescued as its superclass");
  r = load(cxt, "host_fail('out')\n");
  check(M->exc != nullptr, "a C++ raise out of a load sets M->exc");
  if (M->exc) {
    mrb_value exc = mrb_obj_value(M->exc);
    check(std::strcmp(mrb_obj_classname(M, exc), "HostError") == 0 &&
              mrb_integer(mrb_iv_get(M, exc, mrb_intern_cstr(M, "@code"))) == 42,
          "the same exception object (its class and its instance variable)");
  }

  // ---- a syntax error, and a raise in a top level ----
  r = load(cxt, "def broken(\n");
  check(M->exc != nullptr && mrb_obj_is_kind_of(M, mrb_obj_value(M->exc), mrb_exc_get(M, "SyntaxError")),
        "a syntax error is a SyntaxError in M->exc");
  r = load(cxt, "def later = 7\nraise 'top'\n");
  check(M->exc != nullptr && std::strcmp(mrb_obj_classname(M, mrb_obj_value(M->exc)), "RuntimeError") == 0,
        "a raise in a top level is the load's error");
  r = load(cxt, "later + twice(1)\n");
  check(M->exc == nullptr && mrb_integer(r) == 9, "the raising load's definitions stay, and later loads run");
  r = load(cxt, "b = Box.new(7)\n[b.call(3), ->(x) { x + 1 }.call(1)]\n");
  check(M->exc == nullptr && inspect(r) == "[21, 2]", "x.call of a native method named call, and of a lambda");
  // ---- self calls of names a load does not define: an earlier load's, a later one's, and builtin-named ones ----
  r = load(cxt,
           "class Early\n"
           "  def reach = later_name\n"
           "  def with_args = later_sum(2, 3)\n"
           "  def with_block = later_each { 5 }\n"
           "  def builtin_named = [self != self, self.z]\n"
           "  def debug = $DEBUG\n"
           "end\n");
  check(M->exc == nullptr, "a load that calls names defined by none yet runs");
  r = load(cxt,
           "class Early\n"
           "  def later_name = :later\n"
           "  def later_sum(a, b) = a + b\n"
           "  def later_each = yield + 1\n"
           "  def z = 26\n"
           "end\n"
           "$DEBUG = true\n"
           "e = Early.new\n"
           "[e.reach, e.with_args, e.with_block, e.builtin_named, e.debug]\n");
  check(M->exc == nullptr && inspect(r) == "[:later, 5, 6, [false, 26], true]",
        "self calls reach methods that a later load defines, and a module reads $DEBUG");
  // ---- keyword arguments from one load into another's methods ----
  r = load(cxt,
           "def kw_top(a, b: 2) = [a, b]\n"
           "class Kw\n"
           "  attr_reader :v\n"
           "  def initialize(x, y: 5) = @v = [x, y]\n"
           "  def self.req(a:, c: 0) = [a, c]\n"
           "end\n");
  check(M->exc == nullptr, "a load of keyword methods runs");
  r = load(cxt, "[kw_top(1), kw_top(1, b: 9), Kw.new(1).v, Kw.new(1, y: 7).v, Kw.req(a: 3), Kw.req(c: 4, a: 3)]\n");
  check(M->exc == nullptr && inspect(r) == "[[1, 2], [1, 9], [1, 5], [1, 7], [3, 0], [3, 4]]",
        "keyword arguments reach another load's methods");
  // ---- a Kernel function another load redefines: a later load's call of it is that method, not the builtin ----
  r = load(cxt,
           "module Kernel\n"
           "  def sleep(seconds = nil) = [:slept, seconds]\n"
           "  def rand(*args) = [:rolled, args]\n"
           "end\n");
  check(M->exc == nullptr, "a load that redefines Kernel's sleep and rand runs");
  r = load(cxt,
           "def nap = sleep(3)\n"
           "class Napper; def nap = sleep; end\n"
           "[sleep(1), rand(6), [2].map { |s| sleep(s) }, nap, Napper.new.nap, Fiber.new { sleep(4) }.resume]\n");
  check(M->exc == nullptr &&
            inspect(r) == "[[:slept, 1], [:rolled, [6]], [[:slept, 2]], [:slept, 3], [:slept, nil], [:slept, 4]]",
        "a later load's sleep and rand are the redefined ones");
  // ---- a call of an iterator's name with no block, loaded before the class that defines it (MODULE_BLOCKLESS) ----
  r = load(cxt,
           "class Asker\n"
           "  def index(x) = x.index\n"
           "  def others(x) = [x.select, x.find, x.keep_if]\n"
           "end\n");
  check(M->exc == nullptr, "a load that calls methods no class has yet runs");
  r = load(cxt,
           "class Answerer\n"
           "  def index = 5\n"
           "  def select = 6\n"
           "  def find = 7\n"
           "  def keep_if = 8\n"
           "end\n"
           "begin\n  Asker.new.index(Object.new)\nrescue NoMethodError => e\n  missing = e.name\nend\n"
           "[Asker.new.index(Answerer.new), Asker.new.others(Answerer.new), Asker.new.index([3, 4]).to_a, missing]\n");
  check(M->exc == nullptr && inspect(r) == "[5, [6, 7, 8], [3, 4], :index]",
        "the later class's methods answer, and an Array still gives an Enumerator");
  check(world.module_count() >= 7, "the modules are all loaded");

  mrb_ccontext_free(M, cxt);
  mrb_close(M);
  if (failures) {
    std::printf("world test: %d failed\n", failures);
    return 1;
  }
  std::printf("world test OK\n");
  return 0;
}
