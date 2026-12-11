# What scripts/pathb-ssa-build needs of the runtime and the lowering (docs/notes/mrbbc-pathb-speed.md, "pathb-ssa-build"):
# base64 unpack, the sign predicates of a Bignum, String#lines in a program that defines a method `lines` of its own, a
# send to a class or module receiver (cached), and `case ... when Class`.
r = []
# unpack("m"): lenient (skips what is not base64, stops at the padding); "m0": strict
r << "aGVsbG8gd29ybGQ=\n".unpack("m") << "aGVs\nbG8=".unpack("m") << "YQ==".unpack("m0") << "YWI=".unpack("m0")
r << "".unpack("m") << "YWJj".unpack1("m0") << "YW Jj!".unpack1("m")
bad = ["YQ", "YQ=", "Y===", "YR==", "YW!j"].map do |s|
  s.unpack1("m0")
rescue ArgumentError => e
  e.message
end
r << bad
# zero?, positive?, negative? and nonzero? of a Bignum
big = 2**70
r << big.zero? << big.positive? << big.negative? << (-big).negative? << (-big).positive? << (big - big + 1).zero?
r << (big.nonzero? == big)
# a program attribute named lines: a String's lines is still the builtin
class Chunk
  attr_reader :lines
  def initialize(text) = @lines = text.lines.map { |l| l.chomp }
end
r << Chunk.new("a\nb\nc").lines << "x\ny\n".lines
# sends to a class and a module receiver, repeated (the site's cache), and after a redefinition
module Util
  def self.twice(x) = x * 2
end
class Maker
  def self.make(n) = [n] * n
end
s = 0
5.times { |i| s += Util.twice(i) + Maker.make(i).size }
r << s
module Util
  def self.twice(x) = x * 3
end
r << Util.twice(2)
# case/when against classes and modules
kinds = [1, "s", :y, [1], { a: 1 }, nil, 2.5, Chunk.new("")].map do |v|
  case v
  when Integer then :int
  when String, Symbol then :text
  when Enumerable then :enum
  when Chunk then :chunk
  when nil then :nil
  else :other
  end
end
r << kinds
r
