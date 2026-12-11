# The walking pool: an object header without a list link

Status: **default pool allocator (value 8 and 16, not MMTk, not ASan, not the 4-byte arena).** The other allocators keep the
object list.

## What changed

- The header (`GCHdr`, `tests/mrbbc/runtime/mrbrt_internal.h`) has no `next` pointer when `MRBBC_GC_WALK` is 1. It is 8
  bytes: `size`, `kind`, the flag bits, `block`. Before, it was 16 bytes with the list link first.
- The pool's chunks are walked by the sweep. A cell is `block * 16` bytes, so the next cell starts at the end of this one.
  A free cell has kind 0 and its free-list link in its first payload word (`POOL_LINK_OFF`).
- A big object (malloc'd, block 0) has an 8-byte `BigLink` in front of its header, and the sweep walks `big_objects`.
- The kind byte stays 4 bytes before the object and the flag byte 3 before it, in both headers, so the lowered code is
  unchanged (`kKindBeforeObject`, `kFlagsBeforeObject` in `tools/mrbbc/mrb_lower.cpp`).

## What it saves

Each pooled object is 8 bytes smaller, so a cell of the same payload can be one size class smaller: the memory an allocation
takes is what its header needs plus its payload, rounded to 16.

## Limits

- Under MMTk, the arena (value 4 on a 64-bit host) and the ASan build the list stays. Those have their own cells.
- The world image's search for a frame (`wi_frame_owner`) walks the objects through `gc_each_object`, which covers both.

## Checks

`tests/mrbbc/runtime/run.sh` (gc_test and weak_test at the automatic threshold and at 1, fiber_test, the native gem
tests), gc_test and weak_test at value layouts 4 and 16 and with conservative roots, and `tests/mrbbc/lower/run.sh` (779
programs match mruby 4.0, 413 runtime errors match, 59 refused as expected). UBSan on gc_test and weak_test with the walking
pool is clean. The desktop engine rebuilt on this runtime passes `scripts/rpg2k/boot_check.bash` (New Game to the map, and the
battle troop).

The ASan build (list allocator) of gc_test failed on the test's own unrooted String in a garbage loop, not in the runtime; it
passes with Integers there (commit 15456cfd).
