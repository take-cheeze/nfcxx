- mrbbc lowers a rescue around a `begin ... ensure` (a method's, a block's or the main program's rescue around the whole
  ensure): the ensure's regions run in the rescue's region, so a raise in the body or the ensure clause runs the clause once
  and reaches the rescue, and return, break, next and retry through the clause behave as in CRuby
  (`tests/mrbbc/lower/rescue_around_ensure*.rb`).
- mrbbc lowers a class or module opened in a `class << self` body: a constant of the singleton class named
  `#<Class:0x...>::Name` as in CRuby 4.0, visible to the methods of that body and the class's own scope only
  (`tests/mrbbc/lower/sclass_class.rb`).
- The Ruby RITE emitter (`bc2cpp/tools/mrbc_rb`) compiles a Range over several lines whose right end starts on the operator's line
  (`a..(\n b - 1\n)`), with the fork's line numbers.
