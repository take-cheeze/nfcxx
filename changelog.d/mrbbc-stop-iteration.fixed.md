- mrbbc preserves exception identity and instance variables across re-raises and
  returns `StopIteration#result` from `Kernel#loop`, including subclasses.
