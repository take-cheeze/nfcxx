- mrbbc: a method that `initialize` runs before the first store of an instance variable could read the unset slot's raw word
  in its fast code and crash; it reads nil.
