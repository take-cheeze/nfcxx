- mrbbc: `scripts/mrbbc-eval-units.rb discover --interp` finds the strings of class-scope eval without CRuby: nfcast-rb runs the program,
  the runtime records each string without a unit (`MRBBC_EVAL_RECORD`) and answers nil, and rounds repeat until no new string
  appears (a string reached only after an earlier one ran is found on a later round). `instance_eval` of a class and
  the strings of an anonymous class (key `#<anon:N>`, the order the classes were made in) are units too.
