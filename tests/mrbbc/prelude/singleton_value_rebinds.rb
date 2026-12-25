# (class << x; self; end) as a value redefines methods that calls in the class could otherwise bind to directly
class Reb
  def self.which = :first
  def self.ask = which
  def self.meta = (class << self; self; end)
end
p Reb.ask
Reb.meta.class_eval { define_method(:which) { :second } }
p Reb.ask, Reb.which
Reb.meta.send(:define_method, :which, -> { :third })
p Reb.ask, Reb.meta.equal?(Reb.singleton_class), Reb.meta.inspect
class Still
  def self.which = :first
  def self.ask = which
end
p Still.ask
