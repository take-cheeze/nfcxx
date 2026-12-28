# Ractor in mrbbc

A `Ractor` of a closed program is a forked process. Its heap is a copy of its maker's, so nothing of mrbrt's runtime is
shared between threads and every static rule of the closed world stays true in it. Ractors run on their own processors.

- **What there is:** `Ractor.new(*args, name:) { }`, `value` (`take`), `join`, `send` / `<<`, `Ractor.receive`,
  `Ractor::Port` (`new`, `send` / `<<`, `receive`, `close`, `closed?`), `Ractor.select` of ports and ractors,
  `Ractor.current`, `Ractor.main`, `default_port`, `Ractor[]`, `name`, `make_shareable` (its argument), `RemoteError`
  (with `ractor` and `cause`), `ClosedError`. `tests/mrbbc/runtime/ractor_prelude.rb` is the whole of it, compiled into a
  program that calls `Ractor.new` or `Ractor::Port.new`.
- **A port is a pipe**, so a process writes it only when it was forked after the port was made. A ractor gets a port as an
  argument of `Ractor.new`, as `Ractor.main`, or as a ractor made before it. A port cannot be sent in a message.
- **Cost:** a ractor costs about 1 ms to start. On 4 processors, 8 ractors of 260 ms of work each take 0.55 s, 3.7 times
  less than one after another; of 2 ms each, ractors take about as long as, or longer than, not using them.
- **Isolation is checked by the build** (`bc2cpp/tools/script_world/ractor_check.rb`): the block written at `Ractor.new`
  uses no outer local, global (but its standard streams), instance or class variable, and sets no constant. CRuby raises
  there when it runs; this build refuses. What a *method called from the block* writes is not checked: the ractor changes
  its own copy, where CRuby raises Ractor::IsolationError.
- **Messages and values are `Marshal`'s** (through a pipe): plain data, unless the program has the prelude's Marshal.
  Anything may be an argument of `Ractor.new`, since the fork copies it. A `Struct.packed` array made with `shared` is one
  memory for all of them (mrbbc-packed-struct.md).

## Differences from CRuby

- No `Ractor.yield`, `monitor`, `move:`, `Ractor.count` or `store_if_absent`.
- A ractor that raises prints nothing; `value` raises RemoteError, whose cause is a RuntimeError of "Class: message".
- When the program ends, a ractor waiting in `receive` or `select` ends; one still computing goes on until it waits or
  finishes. `at_exit` blocks never run in a ractor.
- A thread that waits in `receive` or `select` blocks the other green threads of its process.
- `ractor.send(:name)` is refused when no method of the program has the name (the reflective `send`'s rule): use `<<`.
- A `value` of much data blocks its ractor until it is read, and a `send` of much data waits for its receiver to read.
- It needs the host layer's `fork` (`MRBBC_HOST_IO` / libuv).
