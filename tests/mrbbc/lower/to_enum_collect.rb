# to_enum / enum_for without a block, of a program method: the Array of the values the method yields (the Enumerator's
# to_a; mrbbc_to_enum). The method runs at once; each value is one yield's argument, or an Array of several.
class Lines
  def initialize(text)
    @text = text
  end

  def each(*args, &block)
    return to_enum :each unless block
    @text.split("\n").each { |l| block.call(l) }
  end

  def pairs(sep)
    return enum_for(:pairs, sep) unless block_given?
    @text.split("\n").each_with_index { |l, i| yield l + sep, i }
  end

  def plain
    to_enum
  end

  def none
    return to_enum(:none) unless block_given?
  end
end

l = Lines.new("a\nbb\nccc")
puts l.each.to_a.inspect
puts l.each.count
puts l.each.map { |x| x.length }.inspect
puts l.pairs("!").to_a.inspect
puts l.plain.to_a.inspect
puts l.none.to_a.inspect
l.each { |x| puts x }
