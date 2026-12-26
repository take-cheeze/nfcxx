- mrbbc: loops over core values (`each`, `map`, `select` ... of an Array, a Hash, a Range or an Integer) run in place again in
  programs with the closed world's prelude. A class of any program that defines `each` used to turn all of them into calls; now
  the loop asks at run time whether the receiver's class still has its builtin. An operator of a program's object
  (`v + d`) keeps the method it found per class, and `new` of a simple `initialize` fills the instance in place: creating
  and adding small objects is about twice as fast.
