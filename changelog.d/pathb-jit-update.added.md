- `tools/pathb-jit`: units after the link. `pathb_jit_update` compiles and loads one more unit into a linked context; with `pathb_jit_slots` an exported function
  of it that an earlier unit has is new code for that function, which every later call runs (one atomic store to the function's slot; pointers to the function stay
  equal). `pathb_jit_remove` and `pathb_jit_collect` free later units and replaced code with their unwind tables and debugger entries. Slots cost a call two
  instructions and `kfib` 10% of its time, so they are off by default (`docs/notes/pathb-jit.md`, "After the link").
