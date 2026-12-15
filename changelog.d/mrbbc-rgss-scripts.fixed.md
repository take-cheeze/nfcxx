- nfcast-rb's World runs a native's `mrb_funcall` of an IO's `write`, `read` and `getc` (a Marshal dump to a File, a load
  from one) through its prelude; it raised NotImplementedError.
- mrbbc's mruby compatibility layer answers `mrb_obj_respond_to(M, class, name)` from the class's methods (program and
  native); it was always false, so a native's check for `_dump` or `marshal_dump` never saw them.
- mrbbc lowers a self call of an Object method that the program also defines on some class (`def class` in one class,
  `self.class` in another): self's method when it has one, else the builtin. It was refused.
- mrbbc lowers `instance_variables` (of self or a receiver): the names in the order they were first set
  (`tests/mrbbc/lower/instance_variables_list.rb`).
