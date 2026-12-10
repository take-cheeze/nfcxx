- The world dump traces reflective call sites (`docs/notes/mrbbc-world-dump.md`, "Reflective sites"): in a method body,
  each `send`, `__send__`, `public_send`, `method`, `respond_to?` (and the like) with a name argument records the names it
  was called with. `mrbbc_lower --trace-reflection` emits the record calls, and the runtime's `mrbbc_world_site` keeps
  the names. Each site is identified by its method body, the irep path from that body and the call's pc. The dump writes
  them as `reflective_sites` and `trace` in `app.json` and `world.json`. With `scripts/mrbbc-world-dump.rb --until exit`
  (`MRBBC_WORLD_DUMP_UNTIL=exit`), the trace runs past the entry to the program's end.
- bc2cpp's main-root reachability can use that trace: with `BC2CPP_WORLD_TRUST_TRACE=1`, a traced site in a method body
  is bounded by its traced names, and the bodies they do not reach are pruned. This is opt-in because a trace is
  evidence, not a proof. Without it, every body is kept as before, and the reachability output and `BC2CPP_MAIN_REPORT`
  (`would_prune_if_trace_trusted`) list what trusting the trace would prune. A site is never trusted when the trace
  stopped at the entry, is incomplete, or saw a reflective name.
