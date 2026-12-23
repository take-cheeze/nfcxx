- nfcast-js: `State::max_c_stack` (192 KiB by default) bounds the C stack the parser, the compiler and JavaScript called
  from C recurse on: past it the program gets a `SyntaxError` ("Too much nesting") or a `RangeError`. A sum of a few
  hundred terms, a `valueOf` recursing 1000 deep and the `join` of deeply nested arrays ended the process on a 256 KiB
  stack (and a sum of 20,000 terms on any). Chains of binary and logical operators are now compiled in a loop, at any
  length; nesting is bounded by bytes, not by a count of 400, which lets through about twice the parentheses.
  `tests/nfcast-js/deep.py`.
