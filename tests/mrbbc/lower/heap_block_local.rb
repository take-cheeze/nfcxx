# A method that makes a block reads and writes its own local through the block, on the heap frame.
def mk(a)
  b = a * 3
  x = [1, 2].map { |q| q + b }
  x.size + b
end

mk(4)
