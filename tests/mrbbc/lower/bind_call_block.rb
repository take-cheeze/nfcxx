class A
  def each_two; yield 1; yield 2; end
  def plus(n, &b) = [n, b.call(n)]
  def kw(a, b: 2, &blk) = [a, b, blk ? blk.call : nil]
end
m = A.instance_method(:plus)
def fwd(um, obj, ...) = um.bind_call(obj, ...)
km = A.instance_method(:kw)
def via(um, obj, *args, &block) = um.bind_call(obj, *args, &block)
[m.bind_call(A.new, 5) { |x| x * 3 }, A.instance_method(:each_two).bind_call(A.new) { |x| x }, via(m, A.new, 7) { |x| x + 1 }, km.bind_call(A.new, 1, b: 3) { 9 }, fwd(km, A.new, 4, b: 5) { 6 }]
