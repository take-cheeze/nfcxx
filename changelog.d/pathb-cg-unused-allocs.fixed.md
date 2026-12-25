- Path B: `tools/pathb-cg` gives no room in the frame to an `alloc` whose loads became values and whose stores went. Code that keeps
  each temporary in memory, as mrbbc's does, had frames of up to 100 times QBE's size, and deep recursion ran out of stack.
