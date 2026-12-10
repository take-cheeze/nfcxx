# A String literal that is the right operand of == or != (mrbbc_eq_strlit, mrbbc_str_new_cmp): a String on the left
# compares bytes; any other left operand gets a new, unfrozen String, which its == may keep and change.
class Keeper
  attr_reader :seen
  def initialize
    @seen = []
  end

  def ==(other)
    other << "!"
    @seen << other
    other.frozen?
  end
end

def space?(c)
  c == " " || c == "\t" || c == "\n"
end

def not_paren?(c)
  c != "(" && c != ")"
end

r = []
text = "a (b)\tc\n"
i = 0
while i < text.length
  c = text[i]
  r << [c, space?(c), not_paren?(c)]
  i += 1
end
r << ("" == "") << ("ab" == "ab") << ("ab" == "ac") << ("abc" == "ab") << ("é" == "é")
r << (nil == "x") << (1 == "1") << (:a == "a") << ([] == "") << ("y" == "y")
k = Keeper.new
r << (k == "lit") << (k == "lit") << (k != "z") << k.seen << k.seen[0].equal?(k.seen[1])
# a loop: the literal's String is not shared with the program's values
words = %w[x y x z]
n = 0
words.each { |w| n += 1 if w == "x" }
r << n
# != after a String that changes
s = +"ab"
r << (s != "ab")
s << "c"
r << (s != "ab") << (s == "abc")
r
