mrbbc lowers a self call of `merge!` (with or without a block), `slice` (splat arguments included), `name` and
`singleton_class?` in a method of a reopened core class or of a module whose self is one (ActiveSupport's `Hash#slice!`,
`deep_merge!`, `autoload` and `mattr_reader`), as an explicit call on self with CRuby semantics: self's core method, and
NoMethodError for a self with none. `singleton_class?` is a new runtime builtin (`MRBBC_M_SINGLETON_CLASS_P`): false for a
class or module (the lowering makes no singleton class values), NoMethodError for any other receiver.
