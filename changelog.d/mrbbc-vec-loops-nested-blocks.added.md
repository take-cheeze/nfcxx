- mrbbc `VEC_LOOPS`: a block in a block runs as chunks where it reads or writes locals of the frame two out
  (`rows.times { n.times { |i| c[i] = a[i] + b[i] } }`, `reps.times { a.each { |x| s += x } }`): 1.4 s to 0.09 s for a
  store loop and a sum over 4,096 items.
