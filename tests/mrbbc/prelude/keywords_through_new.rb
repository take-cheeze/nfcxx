# The keywords that ruby2_keywords keeps reach initialize through new with a splat, with and without a block
class Mw; attr_reader :a; def initialize(app, header:) = @a = [app, header]; end
class Plain; attr_reader :a; def initialize(app, *o) = @a = [app, o]; end
class MM; attr_reader :klass, :args, :block; def initialize(k, a, b) = (@klass = k; @args = a; @block = b)
  def build(app) = klass.new(app, *args, &block); end
class Stack
  attr_reader :m; def initialize = @m = []
  def use(klass, *args, &block) = m.push(bm(klass, args, block)); ruby2_keywords(:use)
  def insert(index, klass, *args, &block) = m.insert(index, bm(klass, args, block)); ruby2_keywords(:insert)
  alias_method :insert_before, :insert
  def insert_after(index, *args, &block) = insert(index + 1, *args, &block); ruby2_keywords(:insert_after)
  def bm(k, a, b) = MM.new(k, a, b)
end
class Proxy; def initialize = @ops = []
  def use(...) = @ops << -> s { s.use(...) }
  def insert_before(...) = @ops << -> s { s.insert_before(...) }
  def insert_after(...) = @ops << -> s { s.insert_after(...) }
  def merge(o) = (@ops.each { |x| x.call(o) }; o); end
pr = Proxy.new; pr.use(Mw, header: "h"); pr.insert_before(0, Mw, header: "i"); pr.insert_after(0, Mw, header: "j"); pr.use(Plain, 1, { a: 2 }); pr.use(Plain); pr.use(Plain, b: 3)
p pr.merge(Stack.new).m.map { |x| x.build(:app).a }
s = Stack.new; s.use(Mw, header: 1); s.insert_after(0, Mw, header: 2); p s.m.freeze.reverse.inject(:x) { |a, e| e.build(a) }.a.last, s.m.map { |x| x.build(0).a }
class Mb; attr_reader :a; def initialize(app, header:, &b) = @a = [app, header, b&.call]; end
class Sb; def use(klass, *args, &block) = [klass, args, block]; ruby2_keywords(:use); end
def t(n) = (p [n, yield]) rescue p([n, $!.class, $!.message])
s = Sb.new
k, a, b = s.use(Mb, header: 1) { 7 }
t(1) { Mb.new(0, *a).a }
t(2) { Mb.new(0, *a, &b).a }
t(3) { Mb.new(0, *a) { 3 }.a }
t(4) { k.new(0, *a) { 3 }.a }
t(5) { k.new(0, *a, &b).a }
t(6) { k.new(0, *a, &nil).a }
t(7) { k.send(:new, 0, *a, &b).a }
