# PIECE's assumption broken by an alias of << in String and a def of chr in Integer: the program's methods run, and get a String
# that is theirs to change (ary_operand_core; piece.rb is the path that does not make it).
class String
  def app(o)
    o.concat("!")
    [self, o]
  end
  alias old_app <<
  alias << app
end
class Integer
  def chr = [:chr, self]
end
def lit(o) = o << "lit"
def num(a, i) = a.push(i.chr)
[lit("a".dup), num([], 65)]
