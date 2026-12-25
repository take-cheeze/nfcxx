# super to an alias of a core method, with a splat: its target runs once, also where the calls share one dispatcher.
class Base
  alias send_action send
  def run(...) = send_action(...)
end
module Implicit
  def send_action(method, *args)
    ret = super
    [ret, @n]
  end
end
class Child < Base
  include Implicit
  def pick(*a)
    @n = (@n || 0) + 1
    a
  end
end
Child.new.pick
class Other
  def send_action(m) = m
end
r = Child.new.run(:pick)
s = Child.new.run(:pick, 1, 2)
[r, s]
