- nfcast (`lib/ast`) has a memory limit: `State::memory_limit` or `NFCAST_MEMORY_LIMIT=64M`. A script that goes past it gets
  "not enough memory", which `pcall` catches, as in Lua.
- The host can report memory the collector does not allocate (`State::adjust_bytes`), including the buffers a host object owns
  (`State::host_bytes`), so the collector runs as often as that memory needs.
- `collectgarbage("setpause", n)` and `State::gc_pause` set when the next collection runs.
- `docs/notes/luajit.md`, "Garbage collection", compares this with LuaJIT's planned collector: issue #38 and the design on the old
  LuaJIT wiki, read from a mirror.
