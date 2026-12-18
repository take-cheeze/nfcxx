- mrbbc lowering: Kernel's `require`, `require_relative`, `raise` and `fail` called on self in a `class << self` body (and its
  blocks) are lowered (the closed world's no-op load and Kernel#raise; securerandom's `begin require 'openssl' rescue ...`);
  `raise Cls, message, backtrace, cause: e` (the backtrace argument is not recorded); `to_enum(:m, args) { size }` and
  `enum_for` with a block (`Enumerator#size` calls it: `mrbbc_to_enum_size`); and a send on `A::B` of a constant the program
  never defines (an autoloaded one of a closed world: `ActiveSupport::ExecutionContext.set(...)`) raises NameError when it runs
  instead of being refused. `tests/mrbbc/lower/class_body_kernel_calls.rb`, `raise_cause_backtrace.rb`,
  `to_enum_size_block.rb`, `forward_args_block.rb`, `rterr/unknown_scoped_const_send.rb`.
