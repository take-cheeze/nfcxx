- mrbbc lowers more of a `class << self` body: constants of the singleton class (read by the body and the methods defined in
  it), literals, calls on other receivers and blocks that do not use self, `alias_method` and `alias` of singleton methods,
  and `protected` with no arguments; what acts on self (a self call such as `define_method` or `delegate`, `self`, instance
  variables, a nested class) stays refused, now named in the refusal. `private_constant` of a class or module body is
  lowered with CRuby's semantics (the pinned mruby has none): an explicit scope's read (`Foo::X`) of a private constant is
  NameError `private constant Foo::X referenced`, while unqualified reads keep working. In the Discourse census this takes
  the refusals from 15555 to 15463 (mrbbc's own from 1403 to 1308).
