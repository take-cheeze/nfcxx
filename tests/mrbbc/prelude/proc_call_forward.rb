# frozen_string_literal: false

# Proc#call given (...) in a program that defines `call`: arguments, keywords and the block
module Sv
  module CM
    def call(context = {}, &actions)
      return new(context) unless block_given?
      [:run, self, context]
    end
  end
end
class Sx; extend Sv::CM; def initialize(c) = @c = c; end
class Reg
  def initialize = @r = {}
  def add(n, &b) = @r[n] = b
  def lookup(sym, ...)
    r = @r[sym]
    if r then r.call(sym, ...) else 0 end
  end
end
r = Reg.new
r.add(:x) { |s, a = 1, k: 2, &b| [s, a, k, b&.call] }
p r.lookup(:x), r.lookup(:x, 5), r.lookup(:x, k: 3), r.lookup(:x, 1) { 9 }
class Kls2; def initialize(*a, **k) = @a = [a, k]; attr_reader :a; end
r.add(:y) { |_, *args, **k| Kls2.new(*args, **k) }
p r.lookup(:y, 1, z: 2).a, r.lookup(:y).a
p Sx.call({}).class, Sx.call { 1 }
