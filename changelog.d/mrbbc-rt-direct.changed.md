mrbbc: the lowered code reaches the runtime's hottest state by name (RT_DIRECT), and cached hits jump past their slow call.
Optcarrot over 180 frames: 30.36G to 26.38G instructions (−13%).

- The runtime exports `mrbbc_rt_gc_top`, `mrbbc_rt_alias_owner`, `mrbbc_rt_unwind_pending`, `mrbbc_rt_ivar_epoch` and
  `mrbbc_rt_meth_epoch` (mrbrt.h). Inside the runtime they keep their old names through macros.
- ENTER_INLINE links a method's frame record in place, and every function's exit unlinks it, instead of calling
  `mrbbc_frame_link` and `mrbbc_gc_leave`.
- The check after a call loads the pending-exit flag instead of calling `mrbbc_unwinding`.
- An ivar cell's hit compares the epoch itself, without an empty-cell test. A send cell's hit reads the method epoch and
  clears the alias owner by name.
- A hit of an ivar or send cell jumps to a label past the runtime call; it set a flag that was tested again.
- The C emitter takes an `mrbbc_rt_*` name as mrbrt.h's declaration. `--no-rt-direct` keeps the calls and the cells'
  pointers.
