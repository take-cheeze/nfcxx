- The Ruby bytecode emitter (`mrbc_rb`) compiles `begin ... break if x ... end until true` (a one-pass loop with a `break`, as CRuby's
  `time.rb` uses): the break leaves the loop. It was Unsupported ("break outside a while or until loop"), which stopped the
  closed-world build of ActiveRecord's source list. The same body without a `break` compiles as before.
