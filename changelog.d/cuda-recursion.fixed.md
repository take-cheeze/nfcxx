- CUDA device code: a comparison chosen by `?:` (`c ? a < b : a > b`) was refused by the PTX emitter.
- The IR passes inlined the functions of a mutual recursion into each other up to the depth limit, which made a
  recursive-descent parser's IR grow to tens of megabytes. A function in a call cycle is no longer inlined.
