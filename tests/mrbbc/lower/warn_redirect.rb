class Sink
  def initialize
    @lines = []
  end
  def puts(*xs)
    @lines << xs
  end
  def lines
    @lines
  end
end
s = Sink.new
old = $stderr
$stderr = s
r = warn("one", 2)
$stderr = old
[r, s.lines]
