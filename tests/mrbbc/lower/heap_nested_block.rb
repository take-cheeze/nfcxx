# Blocks made by a block read and write the locals of the method through their creators' heap frames.
def mk(a)
  b = a * 3
  x = [1, 2].map { |q| [10, 20].map { |r| r + q + b }.size + b }
  x[0] + x[1] + b
end

mk(4)
