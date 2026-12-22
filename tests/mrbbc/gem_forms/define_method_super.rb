# super() in a define_method body (Sidekiq's log level predicates). Compiled with --mruby41; the .want is CRuby's.
class Base
  def debug? = "base debug"
  def info? = "base info"
  def get(*a, &b) = b ? [a, b.call] : a
end
class Sub < Base
  attr_accessor :local
  %w[debug info].each do |level|
    define_method(:"#{level}?") do
      local.nil? ? super() : local
    end
  end
  def get(*a)
    out = []
    [1].each { out << super() }
    [1].each { out << super() { :blk } }
    out
  end
end
s = Sub.new
first = [s.debug?, s.info?]
s.local = 3
result = [first, s.debug?, s.get(1, 2)]
result
