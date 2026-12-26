# ELEM_FACTS: what `new` passes to initialize, with a class known, one known at run time, a subclass's, and a raise's.
class Item
  attr_reader :v
  def initialize(v) = @v = v
  def twice = @v + @v
end

class Sub < Item
end

class Other
  attr_reader :v
  def initialize(v) = @v = v
  def twice = @v + @v
end

class Wrong < StandardError
  attr_reader :v
  def initialize(v) = @v = v
  def twice = @v + @v
end

p Item.new(2).twice, Sub.new("s").twice
[Item, Other].each { |c| p c.new([1]).twice }
p Other.new(1.5).twice
begin
  raise Wrong, "w"
rescue Wrong => e
  p e.twice
end
p Wrong.new(3).twice
Item.new(4).twice
