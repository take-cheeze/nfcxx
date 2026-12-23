- mrbbc: an instance variable site's cell names the variable's slot by class, with the ivar epoch it learned it at: a read
  or write of another object of the class (or of a subclass with the same layout there) takes the slot without a lookup,
  and a read of a variable the object has not set no longer looks its name up each time.
- mrbbc: a method or block of a class reads and writes `self`'s instance variable slots in place after one guard at its
  entry (`IVAR_DIRECT`, 8-byte layout with inline caches; `--no-ivar-direct` turns it off), for the variables every
  subclass keeps in the same slot.
- mruby_compat: the memo of a Symbol's `mrb_sym` keeps two entries a set, so a native that takes two symbols of one set
  each frame no longer interns both by comparing every name.
