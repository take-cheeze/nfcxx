- `class Foo < BasicObject` in a closed program (mrbbc): `BasicObject` is a constant, and an instance of a class whose chain
  ends at BasicObject (not Object) answers only BasicObject's methods (`==`, `!=`, `!`, `equal?`, `instance_eval`,
  `instance_exec`, `__send__`, `__id__`, `method_missing` ...). A call of any other name (`class`, `inspect`, `is_a?`, `size` ...),
  an operator (`+`, `<=>`), `[]`, a self call and a `send` all go to its `method_missing`, the proxy idiom (Delegator,
  SimpleDelegator, ActiveSupport's proxy objects). `Foo.ancestors`, `superclass` and `BasicObject.instance_methods` list
  BasicObject, `::Kernel.raise`/`format`/... are Kernel module functions, `Kernel.dup` is a module whose `include` gives the
  public Kernel methods except delegate.rb's undefined ones, `alias` and `undef` work in a `class_eval` block, `ruby2_keywords` is
  a no-op, `::Kernel.instance_method(:respond_to?)` and `self.public_instance_methods` in a class body work. CRuby's
  `delegate.rb` (SimpleDelegator and subclasses) compiles and runs as part of a closed program
  (`tests/bc2cpp/mrbbc_delegate.rb`).
