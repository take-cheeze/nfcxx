- mrbbc lowering: a program that defines `Symbol#to_proc` is refused. The block of a `&:name` is lowered as the call of the
  method named, so the program's method was passed over without a word (mruby calls it).
