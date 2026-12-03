# A method with a rescue makes a block: the block and the rescue clause both read the method's local, on the heap frame.
def mk(a)
  b = a * 2
  x = [1, 2].map { |q| q + b }
  begin
    raise "boom" if a > 100
    x[0] + x[1] + b
  rescue
    0
  end
end

mk(4)
