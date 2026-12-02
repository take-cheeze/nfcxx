# Lambdas that read none of their creator's locals: called in the method that made them, with strict arity. Compared with CRuby.
module Lam
  def self.plain
    l = ->(x) { x * 2 }
    l.call(4)
  end

  def self.noargs
    l = -> { 7 }
    l.call
  end

  def self.ret
    l = ->(x) { return x + 1; 99 }
    l.call(1) + 10
  end

  def self.strict
    l = ->(x, y) { x + y }
    l.call(1)
  end

  def self.rescued_arity
    l = ->(x) { x }
    begin
      l.call(1, 2)
    rescue ArgumentError
      "arity"
    end
  end
end
