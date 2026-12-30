- mrbbc: the lowering's output no longer depends on the allocator. The ireps of a program were in one heap block per
  parent, and the lowering keys many containers by an irep's address, so what it took from one in iteration order was in
  the order of the blocks' addresses: the instance variable layout of a class reopened in a second body of its module took
  its accessors' names that way (`ivar_layout_prepare`'s walk of `attr_sites`), and nfld's IR had another layout table,
  and the slots that follow from it, under AddressSanitizer's allocator. The ireps are now one array in the file's order
  (`mrb::Module::ireps`; an irep's `reps` is a run of it), so the address order of two ireps is a property of the program.
  The IR of the programs tried is the same as before; `--prune-uncalled`'s note of the first computed send now names the
  first in program order. `owner_call_arms` orders its arms by insertion (subclasses first), not with a `std::sort` whose
  comparison was no ordering for three classes of which two are related, and `fast_body` makes a small Integer's word
  with an unsigned shift (the shift of a negative value, which the sanitizer's shift check reported). The suite
  (`tests/mrbbc/lower/run.sh`) lowers each program a second time under a malloc that hands out addresses in the opposite
  order (`alloc_reverse.c`, `LD_PRELOAD`) and compares the two; `lower/alloc_order.rb` is a program that differed.
