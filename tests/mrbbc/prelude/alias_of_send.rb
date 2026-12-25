# An alias of send, __send__ and public_send, called by super with arguments, a block and a builtin's name (ActionController's
# send_action).
class Base
  alias send_action send
  alias_method :ask, :public_send
  alias call_it __send__

  def show(a, b = 2, *c) = [a, b, c, block_given? ? yield : nil]
  def run(...) = send_action(...)

  private

  def hidden = :hidden
end
module Implicit
  def send_action(method, *args)
    ret = super
    [:after, ret]
  end
end
class Child < Base
  include Implicit
  def pick = 5
end
x = Child.new
p x.run(:pick), x.run(:show, 1), x.run("show", 1, 2, 3, 4), x.run(:hidden), x.run(:is_a?, Base)
b = Base.new
p b.run(:show, 9) { :blk }, b.ask(:show, 1), b.call_it(:hidden), b.send_action(:respond_to?, :hidden, true)
begin
  b.ask(:hidden)
rescue NoMethodError => e
  p e.class
end
begin
  b.send_action(:show)
rescue ArgumentError => e
  p e.message
end
