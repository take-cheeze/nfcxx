- nfcast: `math.min` and `math.max` compare their arguments with `<` and return the argument itself, as Lua 5.4's do. Before, they
  converted strings to numbers (`math.min("10", 9)` was 9, not an error) and refused strings and values with `__lt`; the error for
  values that are not ordered is now `attempt to compare ...`, and for no argument `value expected`.
