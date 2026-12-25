# frozen_string_literal: false

# def in a block that runs in a class body, calling super into a core class
module V
  module CM
    def with_min(v) = (yield if v < 3)
  end
end
class Ma < Hash
  extend V::CM
  with_min(1) do
    def slice(*k) = [:ma, *super]
    def zork = 1
  end
end
p Ma.new.slice(:a), Ma.instance_method(:zork).owner, Object.private_method_defined?(:zork), Object.method_defined?(:zork)
begin; 3.zork; rescue NoMethodError; p 1; end
def z(h, k) = h.slice(*k)
p z({a: 1}, [:a])

class Hash
  def slice2!(*keys)
    omit = slice(*self.keys - keys)
    h = slice(*keys)
    [omit, h]
  end
  def ex(*k) = except(*k)
end
class Mash < Hash
  def self.w = yield
  def ck(k) = k.to_s
  w do
    def slice(*keys) = [:mash, *super(*keys.map { |k| ck(k) })]
    def except(*keys) = [:mashe, *super(*keys.map { |k| ck(k) })]
  end
end
p({a: 1, b: 2}.slice2!(:a), {a: 1, b: 2}.ex(:a))
m = Mash.new; m["a"] = 1
p m.slice2!(:a), m.ex(:a)
