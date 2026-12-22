# A bare format/sprintf with keywords, in a program that defines a format of its own on another class (stripe's log_internal
# beside Benchmark#format): Kernel's where self has none, self's own where it has one. The .want is CRuby's.
class Insp
  def format(x, y = 1) = "own #{x} #{y}"
  def own = [format("a"), format("b", 2)]
end
module U
  def self.log(k) = format("%<key>s=%<v>s", key: k, v: 2)
  def self.mixed(k) = format("%<k>s", k: k)
  def self.pos(k) = sprintf("%05.1f|%s", k, :s)
end
result = [U.log("a"), U.mixed([1, "x"]), U.pos(3), Insp.new.own]
result
