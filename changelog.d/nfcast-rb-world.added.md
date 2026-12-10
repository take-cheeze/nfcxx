- nfcast-rb loads several Ruby modules into one runtime: `nfcast_rb::World` (`lib/ast/rb/nfcast_rb_world.hpp`) compiles
  source at run time as the next module and runs its top level, which returns its last value. A later module calls the
  methods of earlier ones, and reopens and subclasses their classes (`super` included).
- C++ calls Ruby by name (`World::call`), builtins included.
- `mrbbc_lower --module=METHOD_BASE,BLOCK_BASE` lowers such a module. Its method and block numbers start at the bases.
  A send of a name the module does not define is looked up at run time, and the runtime's module hook dispatches it.
  `--native-methods=FILE` names the methods defined outside. Without `--module`, the output is unchanged.
- The mruby compatibility layer has the embedding calls nfcpoly's Ruby language makes (`mruby_host.h`):
  - `mrb_open`, `mrb_close`, `kernel_module` and `ud`;
  - `mrb_ccontext` and `mrb_load_nstring_cxt`, with the error in `M->exc`;
  - `mrb_exc_get`, `mrb_exc_new_str`, and `mrb_exc_raise` of an exception object;
  - methods of a C function with an environment (`mrb_proc_new_cfunc_with_env`, `mrb_proc_cfunc_env_get`,
    `MRB_METHOD_FROM_PROC`, `mrb_define_method_raw`);
  - `mrb_true_p`, `mrb_false_p`, `mrb_immediate_p`, `MRB_TT_CDATA` and `mrb_top_self`.

  `lib/ast/rb/nfcast_rb_mruby.hpp` runs them on a World.
- Changes to existing layer calls:
  - `mrb_obj_is_kind_of` answers for superclasses;
  - `mrb_protect_error` returns the runtime's exception object of the error.
- See "Several modules and run-time definitions" in `docs/notes/nfcast-rb.md`. The tests are in
  `tests/nfcast-rb/multi.sh`, which `tests/nfcast-rb/run.sh` runs.
