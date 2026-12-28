# Ractor in mrbbc

A `Ractor` of a closed program is a forked process. Its heap is a copy of its maker's, so nothing of mrbrt's runtime is
shared between threads and every static rule of the closed world stays true in it. Ractors run on their own processors.

- **What there is:** `Ractor.new(*args, name:) { }`, `value` (`take`), `join`, `send` / `<<`, `Ractor.receive`,
  `Ractor.current` (nil in the main ractor), `Ractor.make_shareable` (its argument), `RemoteError`, `ClosedError`.
  `tests/mrbbc/runtime/ractor_prelude.rb` is the whole of it, compiled into a program that calls `Ractor.new`.
- **Isolation is checked by the build** (`bc2cpp/tools/script_world/ractor_check.rb`): the block written at `Ractor.new`
  uses no outer local, global (but its standard streams), instance or class variable, and sets no constant. CRuby raises
  there when it runs; this build refuses. What a *method called from the block* writes is not checked: the ractor changes
  its own copy, where CRuby raises Ractor::IsolationError.
- **Messages and values are `Marshal`'s** (through a pipe): plain data, unless the program has the prelude's Marshal.
  Anything may be an argument of `Ractor.new`, since the fork copies it. A `Struct.packed` array made with `shared` is one
  memory for all of them (mrbbc-packed-struct.md).

## Differences from CRuby

- No `Ractor::Port`, `Ractor.select`, `yield`, or messages to the main ractor.
- A ractor that raises prints nothing; `value` raises RemoteError, whose cause is a RuntimeError of "Class: message".
- Ractors still running when the program ends are not stopped. Their `at_exit` blocks never run.
- `ractor.send(:name)` is refused when no method of the program has the name (the reflective `send`'s rule): use `<<`.
- A `value` of much data blocks its ractor until it is read, and a `send` of much data waits for its receiver to read.
- It needs the host layer's `fork` (`MRBBC_HOST_IO` / libuv).
