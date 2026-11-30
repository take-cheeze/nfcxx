# Positive limits count fields rather than captured groups; negative limits preserve trailing empties.
result = [
  "a,b,,".split(",", -1), "a,b,,".split(",", 0), "a,b,c".split(",", 1),
  "a,b,c".split(",", 2), "a,b,c".split(",", 20), "".split(",", -1), "".split(",", 1),
  ",,".split(",", -1), ",,".split(",", 2), "abc".split("", -1), "abc".split("", 2),
  "a,b,c".split(/(,)/, 2), "a1b".split(/(x)?\d/, -1), "abc".split(//, 2),
  "a,b".split(nil, 1), "a,b".split(",", 1.9)
]
result
