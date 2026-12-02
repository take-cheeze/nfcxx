# split(" ") is awk-style: runs of whitespace separate, leading whitespace is skipped, and a positive limit leaves the
# rest of the string verbatim as the last field. A trailing empty field follows trailing whitespace unless the limit is 0.
result = [
  " a b ".split(" ", 2), " a b ".split(" ", -1), " a b ".split(" "), "a b  c".split(" ", 2),
  "   ".split(" ", -1), "   ".split(" "), "".split(" ", -1), "a\tb\nc".split(" ", 3)
]
result
