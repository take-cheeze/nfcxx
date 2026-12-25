# private(*names), public(*names) and protected(*names) of names the program computes, private([names]), an empty splat (a
# bare private) and `class << self; private(*names)`; module_function's instance methods are private
class Vis
  def a = 1
  def b = 2
  def c = 3
  def d = 4
  HIDE = %i[a b]
  private(*HIDE)
  protected(*[:c])
  public([:b])
  NONE = []
  private(*NONE)
  def after = 5
  public
  def shown = [a, b, c, after]
  class << self
    def x = 1
    def y = 2
    def z = 3
    private(*%w[x y])
    public(*[:y])
  end
end
module Fn
  def f = 1
  module_function :f
end
class UsesFn
  include Fn
  def call = f
end
def err
  yield
rescue NoMethodError
  :private
end
v = Vis.new
[err { v.a }, v.b, err { v.c }, v.d, err { v.after }, v.shown, err { Vis.x }, Vis.y, Vis.z, Fn.f, err { UsesFn.new.f }, UsesFn.new.call]
