class Conf
  def initialize = @@options ||= {}
  def set(k, v) = @@options[k] = v
  def respond_to?(name, include_private = false) = super || @@options.key?(name.to_sym)
  private
  def method_missing(name, *args, &blk)
    @@options.key?(name) ? @@options[name] : super
  end
end
class App < Conf
  def load
    action_controller.push 3 if respond_to?(:action_controller)
    action_controller
  end
end
c = App.new
c.set(:action_controller, [1])
p c.load
class Dyn
  NAMES = %i[alpha beta]
  attr_accessor(*NAMES)
  def read = alpha
  def initialize = @alpha = 4
end
p Dyn.new.read
class Mm < Conf
  def go(n) = beta || n
end
m = Mm.new
m.set(:beta, 7)
p m.go(1)
begin
  Class.new(Conf) { def go = gamma }.new.go
rescue NameError => e
  p e.is_a?(NameError)
end
