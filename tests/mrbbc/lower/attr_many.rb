# attr_accessor of more than 14 names (mrbc passes them in one array), in a class body and a class << self body.
class Flags
  class << self
    attr_accessor :a1, :a2, :a3, :a4, :a5, :a6, :a7, :a8, :a9, :a10, :a11, :a12, :a13, :a14, :a15, :a16
  end
  # (the value of the call before another such call is made, and it is the names')
  attr_writer :c1, :c2, :c3, :c4, :c5, :c6, :c7, :c8, :c9, :c10, :c11, :c12, :c13, :c14, :c15
  NAMES = attr_accessor(:d1, :d2, :d3, :d4, :d5, :d6, :d7, :d8, :d9, :d10, :d11, :d12, :d13, :d14, :d15, :d16)
  attr_reader :b1, :b2, :b3, :b4, :b5, :b6, :b7, :b8, :b9, :b10, :b11, :b12, :b13, :b14, :b15
  def initialize
    @b1 = 1
    @b15 = 15
  end
  self.a16 = 16
  self.a1 = 1
end
Flags.a8 = 8
f = Flags.new
[Flags.a1, Flags.a8, Flags.a16, Flags.a2, f.b1, f.b15, f.b7, Flags::NAMES.size, Flags::NAMES.last(3)]
