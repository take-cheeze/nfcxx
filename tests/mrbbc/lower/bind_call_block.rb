class A
  def each_two; yield 1; yield 2; end
  def plus(n, &b) = [n, b.call(n)]
end
m = A.instance_method(:plus)
def via(um, obj, *args, &block) = um.bind_call(obj, *args, &block)
[m.bind_call(A.new, 5) { |x| x * 3 }, A.instance_method(:each_two).bind_call(A.new) { |x| x }, via(m, A.new, 7) { |x| x + 1 }]
