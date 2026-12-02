def make(n)
  l = ->(x) { x + n }
  l.call(1)
end
make(2)
