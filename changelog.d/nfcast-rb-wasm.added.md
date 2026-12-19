- nfcast-rb runs on a wasm32 host: a module lowered for 4-byte pointers (`--pointer=4`) is read with the ILP32 layout its
  IR header gives, and `NFCAST_RB_STATIC_CALLS` replaces dlsym and the untyped calls with a table of the runtime's
  functions and objects (`lib/ast/rb/gen_static_table.rb` writes it from `mrbrt.h`), each function called through a thunk
  of its own signature; the trampolines C gets are of the signatures it calls (word parameters).
