# FLT_ARG: a callee that takes a Float unboxed and moves out of the parameter at its last read leaves the slot nil, which
# it must not hand back to the caller as the argument's box (it did, and the caller read nil as a Float).
def g(src, i) = src.at(i).to_i + 1
def total(src)
  s = 0.0
  i = 0.0
  while i < 3.0
    s += g(src, i)
    i += 1.0
  end
  s
end
p total([1, 2, 3, 4])
