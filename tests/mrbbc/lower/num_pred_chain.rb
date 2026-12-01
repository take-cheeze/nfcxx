def sign(n)
  return 0 unless n.nonzero?
  n.positive? ? 1 : -1
end
[sign(4), sign(-4), sign(0), sign(0.5), sign(-0.5), sign(0.0)]
