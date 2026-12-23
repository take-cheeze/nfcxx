# SHL_INLINE: `a << b` of two small integers is shifted in place when nothing leaves the word; a value that grows past a
# small integer, a negative or large count and any other receiver (an Array, a String, a program object) take the call.
class Sink
  def initialize
    @got = []
  end

  def <<(v)
    @got << v * 2
    self
  end

  def got
    @got
  end
end

def shl(a, b)
  a << b
end

out = []
[0, 1, 3, 255, -1, -7, 1 << 20, (1 << 30) - 1, 1 << 40, -(1 << 40)].each do |a|
  [0, 1, 8, 15, 29, 30, 31, 32, 33, 61, 62, 63, 64, 70, -1, -3, -70].each do |b|
    out << shl(a, b)
  end
end
out << shl([1], 2) << shl("ab", "c") << shl("ab", 100) << shl(Sink.new, 4).got
out << shl(1 << 70, 3) << shl(1 << 70, -68) << shl(5, 1 << 3)
out.inspect
