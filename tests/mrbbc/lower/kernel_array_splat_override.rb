def Array(*xs)
  xs.size
end

def wrap(*a)
  Array(*a)
end

wrap(1, 2, 3)
