# A call no method answers runs the receiver's method_missing (mrbbc_method_missing): an explicit receiver, a self call,
# a class's own, and super from it to BasicObject's NoMethodError. (A private method_missing, which mruby 4.1 and
# CRuby use for an explicit receiver's call and the pinned 4.0 does not, is tests/bc2cpp/mrbbc_patterns_mm.rb's.)
class Proxy
  def real = "real"
  def call_self = ghost(1, 2)

  def method_missing(name, *args)
    return "mm:" + name.to_s + args.inspect if name.to_s.start_with?("g") || name == :bar

    super
  end
end

class Klass
  def self.method_missing(name, *args) = "cls:" + name.to_s + args.size.to_s
end

pr = Proxy.new
missed = begin
  pr.other
rescue NoMethodError => e
  e.message
end
[pr.real, pr.grab, pr.bar(3), pr.call_self, Klass.anything(1, 2, 3, 4, 5, 6, 7, 8, 9), missed]
