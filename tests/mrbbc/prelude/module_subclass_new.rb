# frozen_string_literal: false

# A subclass of Module whose initialize only sets an instance variable: its instances are modules
class Mt < Module
  def initialize(k) = @k = k
  def mk(n) = define_method(n) { n }
end
class Rr
  def self.mm
    @mm ||= begin
      mod = Mt.new(self)
      include mod
      mod
    end
  end
  mm.mk(:zed)
end
p Rr.new.zed, Rr.include?(Rr.mm)
m = Module.new
class Rr2; end
Rr2.include(Mt.new(1), m)
p Rr2.ancestors.size - Object.ancestors.size
Rr2.extend(Mt.new(2)); Object.new.extend(Mt.new(1))
Rr2.prepend(Mt.new(2))
p Rr2.ancestors.size - Object.ancestors.size
