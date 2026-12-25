# A proxy's method_missing answers a core iterator's name (each, map) called with a block, also through a proxy of a proxy and a
# forwarded block that is nil (Rack::BodyProxy)
class BodyProxy
  def initialize(body, &block)
    @body = body
    @block = block
  end
  def respond_to_missing?(method_name, include_all = false)
    super or @body.respond_to?(method_name, include_all)
  end
  def method_missing(method_name, *args, &block)
    @body.__send__(method_name, *args, &block)
  end
  ruby2_keywords(:method_missing) if respond_to?(:ruby2_keywords, true)
end
class Chunks
  def initialize(a) = @a = a
  def each(&b)
    return enum_for(:each) unless b
    @a.each { |x| yield x }
  end
end
def run(b)
  out = +""
  b.each { |x| out << x }
  out
end
p run(BodyProxy.new(["a", "b"]) { 1 })
p run(BodyProxy.new(Chunks.new(["a", "b"])) { 1 })
p run(BodyProxy.new(BodyProxy.new(Chunks.new(["a", "b"])) {}) { 1 })
p BodyProxy.new(BodyProxy.new(["a"]) {}) {}.respond_to?(:each)
class Tracer
  def initialize(body) = @body = body
  def method_missing(method_name, *args, &block)
    p method_name
    @body.each(&block)
  end
end
b = Tracer.new(["a", "b"])
b.each { |x| p x }
b.each_with_index { |x, i| p x }
b.map { |x| p x }
b.close
b.foo { 1 }
