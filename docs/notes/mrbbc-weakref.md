# WeakRef in the mrbbc runtime

Status: **wired.** `mrbbc_weakref_new`, `mrbbc_weakref_get` and `mrbbc_weakref_alive` (`tests/mrbbc/runtime/mrbrt.c`,
declared in `mrbrt.h`) are the C API. The Ruby class is the builtin `WeakRef` (with `WeakRef::RefError`):

- `WeakRef.new(target)`: the lowering's `new` of the class (`mrbbc_new_kind` gives 1 for one argument, and
  `mrbbc_class_new` makes the reference with `mrbbc_weakref_make`). A block is refused (NotImplementedError).
- `ref.__getobj__`: the object, or `WeakRef::RefError` ("Invalid Reference - probably recycled") once it is collected
  (`mrbbc_weakref_getobj`).
- `ref.weakref_alive?`: true while the object lives, true for a reference to an immediate (`mrbbc_weakref_alive_p`).

The lowering sends the last two by name (as Fiber#alive?), unless the program defines a method of that name. A
receiver that is not a WeakRef raises NoMethodError. The instance is an ordinary object whose ivar `ref` holds the
foreign reference, so the instance keeps no object alive; the reference is the weak part.

A method that `WeakRef` has none of itself goes to the object (`weakref_forward`), as does `respond_to?`, where the call reaches the
runtime's miss path: in a program that defines `method_missing`, or one lowered with `--compact`. Not done: the forwarding in other
programs (NoMethodError), the methods of Object (`==`, `to_s`, `inspect` are the reference's own), and `ObjectSpace::WeakMap` (see below). The
program's `require "weakref"` is not needed: the class is builtin.

Cycles under the collector: the mark-and-sweep collector frees a cycle with no root whether its back-edge is strong or a
WeakRef (weak_test step 8 counts the objects with `mrbbc_gc_count`: both cycles are kept while a root holds them and both
are gone after it). So under this collector a WeakRef does not free anything that would otherwise leak. Its value is for
reference counting, which the runtime does not do yet: there a cycle leaks unless one edge is weak.

Checks: `tests/mrbbc/runtime/weak_test.c` (step 7: the Ruby methods, RefError, NoMethodError on another receiver; step 8: the cycles) and
`tests/mrbbc/lower/weakref_ruby.rb` (value 8, 4 and 16, and with `MRBBC_GC_THRESHOLD=1`). `ObjectSpace::WeakMap` is not
built: a map needs key lookup and iteration, which costs more than the per-reference handles below.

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
- Cycles: a weak reference breaks a cycle only when the program makes the back-edge weak (WeakRef.new). Reference
  counting alone would still leak the cycle without that.

## Checks

`tests/mrbbc/runtime/weak_test.c` (in `tests/mrbbc/runtime/run.sh`, at the automatic threshold and at
`MRBBC_GC_THRESHOLD=1`): a dead reference reads nil; a reference to an object kept elsewhere reads it; nil and a small
Integer are strong; a thousand references to one object, all dropped, then a collection. It also passes at value layouts
4 and 16, and under AddressSanitizer and UBSan. Without `-DMRBBC_NO_REGEXP=1` the runtime needs the Onigmo tarball
(`onigmo.sh`); the test compiles without it.
