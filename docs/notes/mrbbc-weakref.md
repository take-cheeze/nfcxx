# WeakRef in the mrbbc runtime

Status: **runtime API, tested in C.** `mrbbc_weakref_new`, `mrbbc_weakref_get` and `mrbbc_weakref_alive`
(`tests/mrbbc/runtime/mrbrt.c`, declared in `mrbrt.h`) give weak references to the runtime's objects. The
lowering does not emit them yet, and the Ruby-level `WeakRef` (the `weakref` gem's `WeakRef.new`, `weakref_alive?`,
`__getobj__`) is not wired. `ObjectSpace::WeakMap` is not built: a map needs key lookup and iteration, which costs more
than the per-reference handles below.

## The design

A weak reference is a foreign object of the domain `weak_domain`, so it gets the foreign object's tag, kind, release
callback and mark callback unchanged. Its data is an `MWeakRef`, malloc'd and freed with the object (`weak_release`):

- **A reference to a heap object** (`weak == 1`) keeps no mark on its target. It is linked into a bucket table
  (`weak_bucket`, 1024 chains, keyed by the target's address), and the target's header gets the `weakd` bit.
- **The free of an object with `weakd` set** (`free_object`) calls `weak_clear`, which unlinks each reference to the
  object and sets its target to NULL. Every other object pays one bit test on the free path, and an object nobody
  weakly refers to has no table entry at all.
- **A reference that dies first** unlinks itself in `weak_release`, so the table never holds a freed reference.
- **A reference to an immediate** (nil, a boolean, a Symbol, a small Integer) is strong: the value is kept in the
  `MWeakRef` and marked by `weak_mark`. Such a value never dies, so `alive` is always true for it.

`mrbbc_weakref_get` returns the object (its tag is stored at creation, `tag_of` of the target, so it works in every
value layout) or nil with 0 once the object is collected. A value that is not a WeakRef raises TypeError.

## Costs and limits

- The bit is the eighth bit of the header's flag byte (`GCHdr.weakd`).
- A weak reference costs one malloc and one bucket link; a read costs one indirection.
- Under MMTk the target is put on the sweep's list when a reference is made to it (`gc_list_object`), so that the
  sweep clears its references. The cost is that one object per weak target.
- A reference to an object of a C frame's slot (`mrbbc_new_stack`) is refused with ArgumentError: the collector never
  frees those, so nothing would clear the reference.
- Cycles: a weak reference breaks a cycle only when the program or the lowering makes the back-edge weak. Reference
  counting alone would still leak the cycle without that.

## Checks

`tests/mrbbc/runtime/weak_test.c` (in `tests/mrbbc/runtime/run.sh`, at the automatic threshold and at
`MRBBC_GC_THRESHOLD=1`): a dead reference reads nil; a reference to an object kept elsewhere reads it; nil and a small
Integer are strong; a thousand references to one object, all dropped, then a collection. It also passes at value layouts
4 and 16, and under AddressSanitizer and UBSan. Without `-DMRBBC_NO_REGEXP=1` the runtime needs the Onigmo tarball
(`onigmo.sh`); the test compiles without it.
