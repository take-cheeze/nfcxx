class NamedIteration
  def visit(a, b)
    x = yield(a, b)
    yield(x, b + 1)
  end
  def no_yield
    block_given?
  end
  def hidden
    yield :private
  end
  private :hidden
end
def dynamic_call(target, name, a, b, &block)
  target.__send__(name, a, b, &block)
end
def dynamic_noargs(target, name, &block)
  target.__send__(name, &block)
end
obj = NamedIteration.new
seen = []
result = dynamic_call(obj, :visit, 2, 3) do |a, b|
  20.times { [] }
  seen << [a, b]
  a + b
end
broken = dynamic_call(obj, 'visit', 1, 2) { |a, b| break [a, b] }
def escape_named(obj)
  dynamic_call(obj, :visit, 7, 8) { |a, b| return a + b }
  :unreachable
end
private_result = dynamic_noargs(obj, :hidden) { |value| [value] }
nil_block = dynamic_noargs(obj, :no_yield, &nil)
symbol_block = dynamic_noargs(obj, String.new('hidden'), &:to_s)
[result, seen, broken, escape_named(obj), private_result, nil_block, symbol_block]
