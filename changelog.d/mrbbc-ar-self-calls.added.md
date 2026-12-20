- mrbbc lowering (`tools/mrbbc/mrb_lower.cpp`), ActiveRecord as a closed program (self calls and class bodies):
  a self call of a core class's public method the program does not define (`superclass`, `ancestors`, `wday`, `sec`, `min`,
  `entries`, `sysread` ...) is an explicit call on self (the core method, or NoMethodError); `require`, `require_relative`
  and `autoload` no longer make a program "load code" (they are no-ops of the compiled program), so a self call of any other
  undefined name is a run-time NoMethodError; a keyword parameter list no longer refuses a self call with arguments;
  a call in a `class << obj` body that names a method of Module (`delegate`, `ruby2_keywords`, `private_constant`, a gem's
  class macro) is a call on the singleton class; `class << Const` (also in `class Const`) is a `class << self` body of that
  class (its constants, classes and modules are of its singleton class); `class << obj; end` with an empty body; `$/` and
  `$-0` read "\n"; a symbol with a NUL byte (`:"\0x"`).
  Tests: `sclass_const_target`, `sclass_self_macro`, `self_call_class_names`, `symbol_nul`, `rterr/self_call_undefined_closed`.
