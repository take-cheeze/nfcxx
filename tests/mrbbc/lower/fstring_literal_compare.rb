# frozen_string_literal: true
# A frozen literal that is the right operand of == (mrbbc_eq_fstrlit): a String on the left compares bytes; any other left
# operand gets the literal's frozen String, the same object at every run of the site, as CRuby gives it.
class Keeper
  attr_reader :seen
  def initialize
    @seen = []
  end

  def ==(other)
    @seen << other
    other.frozen?
  end
end

def space?(c)
  c == " " || c == "\t" || c == "\n"
end

def compare(k) = k == "lit"

r = []
"a (b)\tc\n".each_char { |c| r << space?(c) }
r << ("" == "") << ("ab" == "ab") << ("ab" == "ac") << ("abc" == "ab") << ("é" == "é") << ("y" == "y")
r << (nil == "x") << (1 == "1") << (:a == "a") << ([] == "")
k = Keeper.new
r << compare(k) << compare(k) << (k == "lit")
r << k.seen << k.seen[0].equal?(k.seen[1]) << k.seen[0].equal?(k.seen[2])
words = %w[x y x z]
n = 0
words.each { |w| n += 1 if w == "x" }
s = +"ab"
r << n << (s == "ab")
s << "c"
r << (s == "ab") << (s == "abc")
r
