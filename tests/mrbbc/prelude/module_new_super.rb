# a module's `new` that calls super, extended by a class
class A
  class << self; private :new; end
  def self.instance = @instance ||= new(3)
  attr_reader :v
  def initialize(v) = @v = v
end
p A.instance.v
