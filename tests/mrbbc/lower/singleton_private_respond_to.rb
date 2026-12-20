class A; end
sc = A.singleton_class
sc.define_method(:foo2) { 2 }
sc.define_method(:foo3) { 3 }
sc.send(:private, :foo2)
n = :foo3
sc.send(:private, n)
class B
  def self.bar; 1; end
  singleton_class.send(:private, :bar)
end
def try
  yield
rescue NoMethodError => e
  e.class.to_s
end
[try { A.foo2 }, try { A.foo3 }, try { B.bar }, A.respond_to?(:foo2), B.respond_to?(:bar), A.send(:foo2)]
