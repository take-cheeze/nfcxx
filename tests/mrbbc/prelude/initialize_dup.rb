# initialize_dup and initialize_clone, whose super runs initialize_copy; a clone is frozen after them (Net::IMAP::Config)
class Conf
  attr_reader :data, :log
  def initialize = (@data = Struct.new(:a).new([1]); @log = [])
  def initialize_dup(other)
    super
    @data = other.data.dup
    @log += [:dup, frozen?]
  end
  def initialize_clone(other, freeze: nil)
    super
    @data = other.data.clone
    @log += [:clone, frozen?]
  end
  def initialize_copy(other)
    super
    @log = [:copy]
  end
end
c = Conf.new
c.data.freeze
c.freeze
d = c.dup
p d.log, d.frozen?, d.data.frozen?
e = c.clone
p e.log, e.frozen?, e.data.frozen?
class Li < Array
  def initialize_dup(o)
    super
    self << :dup
  end
end
p Li.new([1]).dup, Li.new([1]).clone
class Plain
  attr_reader :x
  def initialize = @x = "a"
  def initialize_copy(o) = @x = o.x + "!"
end
p Plain.new.dup.x, Plain.new.freeze.clone.x, Plain.new.freeze.clone.frozen?
