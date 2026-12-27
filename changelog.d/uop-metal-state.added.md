- `MetalModule::build(program, state)` keeps a state, such as a KV cache, on the GPU between runs; `write` gives weights once, `read` gives a
  state's value, and null pointers in `run_raw` leave an input as it is or an output unread (`docs/notes/uop-metal.md`).
