// The mruby API over an nfcast-rb World: the hooks of the mrbbc compatibility layer (tests/mrbbc/runtime/mruby_compat,
// mruby_host.h) that a host of the mruby API needs at run time. attach_mruby(world) makes mrb_load_nstring_cxt compile and
// run source as the World's next module, and makes mrb_funcall of a name neither a program nor nfcx_builtin has run the
// runtime's builtin of it (World::send). The host includes the layer's mruby.h before this file, as its mruby headers.
#ifndef NFCAST_RB_MRUBY_HPP
#define NFCAST_RB_MRUBY_HPP

#include <string>

#include "mruby.h"
#include "nfcast_rb_world.hpp"

namespace nfcast_rb {

inline bool mruby_load_hook(mrb_state* M, const char* src, size_t len, const char* filename, mrb_value* ret,
                            mrb_value* exc) {
  World* w = World::current();
  RunError err;
  if (!w) {
    err.kind = "ScriptError";
    err.message = "nfcast-rb: no World";
  } else if (w->eval(std::string(src, len), ret, &err, filename ? filename : "-")) {
    return true;
  }
  if (mrbbc_tag(&err.exception) == MRBBC_OBJ) {
    *exc = err.exception;
    return false;
  }
  // a compile error (SyntaxError, or ScriptError for a construct the lowering refuses), or an error the runtime made no
  // object for: an exception object of its class (RuntimeError when the runtime has no such class)
  mrb_value msg = mrb_str_new(M, err.message.data(), static_cast<mrb_int>(err.message.size()));
  *exc = mrb_exc_new_str(M, mrb_class_get(M, err.kind.c_str()), msg);
  return false;
}

inline bool mruby_funcall_hook(mrb_state*, mrb_value recv, const char* name, mrb_int argc, const mrb_value* argv,
                               mrb_value blk, mrb_value* out) {
  World* w = World::current();
  if (!w) return false;
  w->send(recv, name, static_cast<long>(argc), argv, mrbbc_tag(&blk) == MRBBC_NIL ? nullptr : &blk, out);
  return true;
}

// Install the hooks for WORLD (the process's World) and load its prelude, so SyntaxError exists for a load to raise.
inline bool attach_mruby(World* world, RunError* err = nullptr) {
  nfcx_load_hook = mruby_load_hook;
  nfcx_funcall_hook = mruby_funcall_hook;
  RunError e;
  if (world->load_prelude(&e)) return true;
  if (err) *err = e;
  return false;
}

}  // namespace nfcast_rb

#endif
