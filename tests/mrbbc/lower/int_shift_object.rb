class T
  def to_int = 2
end
x = 1 << 100
x >> T.new
