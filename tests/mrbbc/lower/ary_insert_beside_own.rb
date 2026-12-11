# Array#insert(index, value) of a program that defines an insert of its own on another class
class Field
  def initialize
    @chars = []
  end

  def insert(c)
    @chars.insert(@chars.size, c)
    @chars.insert(0, "^")
    @chars
  end
end
r = [Field.new.insert("a"), [1, 3].insert(1, 2), "ac".insert(1, "b")]
r
