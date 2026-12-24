- mrbbc: `Hash#select`, `filter` and `reject` give the block the key and the value, as in CRuby: `h.select { |x| }` got the pair. `Hash#reject!` with a block is lowered.
- mrbbc: `StopIteration` is a builtin class with `result`, so the error of `Enumerator#next` can be rescued (by its name or a bare
  `rescue`) and ends a `loop` in a program that does not define the class itself.
- mrbbc: a call of `cause`, `lineno` and the like reaches the builtin when two or three classes of the program define the name.
- mrbbc: `mrbbc-used-builtins.rb` trims `mrbbc_core_extra` to the codes a program uses too.
