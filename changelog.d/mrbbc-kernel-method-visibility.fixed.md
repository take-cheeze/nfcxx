- mrbbc runtime: `Kernel.private_method_defined?(:exit)` and the other visibility queries answer for Kernel's own builtins
  (its functions private, the rest public), as a class that includes Kernel already did.
