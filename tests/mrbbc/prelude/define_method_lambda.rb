# define_method with a lambda (its super is the defined method's), `(class << x; self; end)` as a value: openssl/digest.rb
class Dig
  attr_reader :a
  def initialize(*a) = @a = a
  %w(MD4 SHA1).each do |name|
    klass = Class.new(self) {
      define_method(:initialize, ->(data = nil) { super(name, data) })
    }
    singleton = (class << klass; self; end)
    singleton.class_eval {
      define_method(:digest) { |data| new.a + [data] }
    }
    const_set(name, klass)
  end
end
p Dig::MD4.new.a, Dig::SHA1.new("x").a, Dig::MD4.digest("q")
class E1; def go(x) = [:base, x]; end
class E2 < E1
  define_method(:go, ->(x) { super(x) + [:e2] })
end
p E2.new.go(1)
class E3 < E1
  [1].each { |i| define_method(:go) { |x| super(x) + [i] } }
end
p E3.new.go(2)
class Sa; end
s = (class << Sa; self; end)
s.class_eval { define_method(:one) { |x| [1, x] } }
p Sa.one(2)
k = Class.new
s = (class << k; self; end)
s.send(:define_method, :two) { |x| [1, x] }
p k.two(2)
s.class_eval { define_method(:one) { |x| [1, x] } }
p k.one(2)
