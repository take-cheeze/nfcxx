# A return in a block within a `->` lambda leaves the lambda, not the method.
def m
  x = [1, 2]
  f = -> { x.each { |v| return v if v > 1 }; 0 }
  f.call
end
[m, "done"]
