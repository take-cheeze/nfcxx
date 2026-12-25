# CHR_SET off: constants that are not always one frozen literal.
LOOSE = " \t"
PICK = LOOSE.size == 2 ? "ab" : "cd"
module A
  SET = "a"
  def self.in?(s) = SET.include?(s[0])
end
module B
  SET = "b"
  def self.in?(s) = SET.include?(s[0])
end
class C
  SET = %w[c d]
  def in?(s) = SET.include?(s[0])
end
def loose(s) = LOOSE.include?(s[0])
def pick(s) = PICK.include?(s[0])
p loose("x"), loose(" ")
LOOSE << "x"
p loose("x"), loose(" "), pick("a"), pick("c")
p A.in?("a"), A.in?("b"), B.in?("a"), B.in?("b"), C.new.in?("c"), C.new.in?("a")
