# The Lua runtime on MMTk (prototype)

Status: **prototype.** `-DLUA54RT_GC_MMTK=1` builds the Lua runtime (`tests/lua54bc/runtime/lua54rt.c`) with its
objects in [MMTk](https://github.com/mmtk/mmtk-core), through the binding the mrbbc runtime uses (`tools/mmtk-mrbbc`,
[mrbbc-mmtk.md](mrbbc-mmtk.md)), instead of its own mark-and-sweep collector ([lua54-pathb.md](lua54-pathb.md),
"Garbage collection"). The default build is unchanged.

```
tests/lua54bc/mmtk/run.sh                    # gc_test.c on both collectors, then the lowered programs when LUA is set
LUA=/path/to/lua-5.4.9 tests/lua54bc/mmtk/run.sh
cc -DLUA54RT_GC_MMTK=1 -c lua54rt.c; cc prog.s lua54rt.o driver.o libmmtk_mrbbc.a -lpthread -ldl -lm -latomic
```

## One binding, two runtimes

The binding's C interface (`mrbbc_mmtk_*`; the prefix is historical) does not depend on mrbbc's objects. A runtime that
links it gives three functions, `mrbbc_mmtk_scan_roots`, `mrbbc_mmtk_scan_object` and `mrbbc_mmtk_weak`, and lays its
cells out the way the binding reads them: a 16-byte header whose 32-bit word at offset 8 is the size of the rest, the
object's reference just past it. mrbbc's `GCHdr` is that header. The Lua runtime keeps its own header (`GCObj`, 24
bytes) and puts the 16 bytes in front of it, so its objects and the lowered code that reads them do not change.

`mrbbc_mmtk_weak` is called in MMTk's weak-reference phase, after the transitive closure, with a tracer: what it gives
the tracer is marked, and when it returns nonzero MMTk completes that closure and calls it again. mrbbc's sweeps and
returns 0; Lua's runs lgc.c's atomic phase there.

## The Lua collector's parts on MMTk

| Part | On MMTk |
| --- | --- |
| Allocation | `gc_alloc` bumps Immix's cursor inline (as mrbbc does) and otherwise calls `mrbbc_mmtk_alloc`; the cell is zeroed (a reused line holds dead objects' bytes). Every object is still linked into `all_objects` and its address put in the set, as before: the set is what the conservative scan checks a word against, and the sweep frees the tables' and varargs' buffers |
| When to collect | The runtime's threshold (twice the live bytes, at least 4 MB, `LUA54RT_GC_THRESHOLD`) and `collectgarbage`, through `handle_user_collection_request`; MMTk's own trigger is the backstop. Collections are enabled when the main function starts (`lua54rt_run_main`) |
| Marking | `mark_obj` gives the object to MMTk's tracer (a thread-local visitor) instead of graying it; `traverse` runs on the GC workers, in parallel (`mrbbc_mmtk_scan_object`). A static string (`str_mode_key`, `str_gc_key`) is not in the set, so it is never given. The weak tables `traverse` finds are pushed under a lock |
| Roots | `mrbbc_mmtk_scan_roots` runs the roots of `gc_collect` (`mark_roots`): the Lua stack, the open upvalues, the string metatable, the iterators, the running main closure, the due finalizers |
| The C stack | Scanned conservatively, as before, but by a GC worker: the program's thread spills its registers (`__builtin_unwind_init`, `setjmp`) and records the lowest address to scan (`mmtk_sp_lo`) before it calls into MMTk (an allocation's slow path, the only place MMTk can start a collection, and `gc_collect`). The worker scans from there to the main function's frame. The objects found are pinning roots; nothing moves anyway |
| "Is it marked" | `OBJ_MARKED`: in the set and `mrbbc_mmtk_is_live` (MMTk's mark bit). The header's `marked` byte is unused |
| The atomic phase | `mrbbc_mmtk_weak`: one ephemeron pass per call (`ephemeron_pass`; when it marks a value, it returns 1 so MMTk propagates and calls again, which is `converge_ephemerons`); then the weak values are cleared, the unmarked objects with finalizers are separated and marked, and it returns 1 for their closure; after that, the ephemerons again, the weak values and the weak keys, and the sweep. The order is lgc.c's and the one `gc_collect` keeps |
| Freeing | The sweep runs at the end of the atomic phase: it unlinks the objects MMTk did not mark, removes them from the set and frees their buffers; MMTk releases the cells after it |
| Finalizers | Unchanged: they run on the program's thread after an explicit collection, and at `lua54rt_close_state` |

## Tests

`tests/lua54bc/mmtk/gc_test.c` includes the runtime and runs as a chunk's main function would, with the Lua stack's
registers as its roots, so it needs no Lua interpreter: a chain of tables made among garbage, weak values (a dropped
table is cleared, a referenced one and a string stay), ephemerons (an entry whose value refers to its own key goes; a
live key keeps its value and what the value refers to), a finalizer (called once, the object and what it refers to are
intact in it, a weak value to it is cleared before it is resurrected), a table only a C local refers to, and the count
falling after a collection. Like the lowered code, it clears the stack below it before each `collectgarbage`
(`scrub_stack`), so that dead frames leave no address to the conservative scan. With the C stack's scan removed the
test crashes, so the scan is what keeps the C local's table.

`tests/lua54bc/mmtk/run.sh` runs it with the runtime's own collector and on MMTk (Immix) at the default threshold and at
`LUA54RT_GC_THRESHOLD=1`, then on MarkSweep and with one GC thread; all pass. CI runs it in the mrbbc job's MMTk leg.
With `LUA` set to a Lua 5.4.9 interpreter it then runs `tests/lua54bc/lower/run.sh` with the runtime built for MMTk
(`RT_CFLAGS`, `RT_LIBS`). That part has not been run yet: neither the runners nor the development container has a Lua
5.4.9, so the lowered programs on MMTk are unchecked.

## What is next

- **The lowered programs on MMTk**, with a Lua 5.4.9 (`LUA=... tests/lua54bc/mmtk/run.sh`), including the suite's two
  stress runs (`LUA54RT_GC_THRESHOLD=1` and `64`), then a performance comparison on the garbage-heavy programs.
- **A precise C stack.** Conservative roots keep Immix non-moving for good; the lowered code would have to keep its
  values in the Lua stack (or registered frames, as mrbbc's do) before a moving plan is possible.
- **The object set.** On MMTk the set and the list are kept only for the conservative scan and the buffers' sweep; MMTk's
  valid-object bits (`vo_bit`, `is_mmtk_object`) could answer "is this word an object" instead, and only the tables and
  varargs would need the list.
- **The other runtimes with no collector** (squirrelbc, mpy, phpfe) can link the same binding: they need the three
  functions and the cell header.
