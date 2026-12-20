# Proc#ruby2_keywords is the Proc itself (delegate.rb's Delegator.delegating_block ends in `lambda { ... }.ruby2_keywords`, and
# DelegateClass hands it to define_method) (CRuby's run).
class Deleg
  def self.delegating_block(mid)
    lambda do |*args, &block|
      target = self.__getobj__
      target.__send__(mid, *args, &block)
    end.ruby2_keywords
  end
end
klass = Class.new(Deleg)
klass.module_eval do
  def initialize(o) = @o = o
  def __getobj__ = @o
  [:upcase, :size, :+, :map].each do |m|
    define_method(m, Deleg.delegating_block(m))
  end
end
l = lambda { |*x| x }
r = [klass.new("abc").upcase, klass.new("abc").size, klass.new("ab") + "cd", klass.new([1, 2]).map { |v| v * 3 }]
r << l.ruby2_keywords.equal?(l) << Deleg.delegating_block(:size).class
r
