# A computed send of a name that rebinds methods or runs code (eval, send) to an object whose class defines it: the program's own
# method, as redis-rb's Redis#eval through DiscourseRedis's method_missing.
class Client
  def eval(script, *keys)
    [:ran, script, keys]
  end

  def send(data)
    [:sent, data]
  end
end
class Proxy
  def initialize(c)
    @c = c
  end

  def method_missing(name, *args, &blk)
    @c.respond_to?(name) ? @c.public_send(name, *args, &blk) : super
  end

  def respond_to_missing?(name, all)
    @c.respond_to?(name, all)
  end

  def call(name, *args)
    @c.public_send(name, *args)
  end
end
pr = Proxy.new(Client.new)
names = %w[ev se].zip(%w[al nd]).map { |a, b| (a + b).to_sym }
[pr.call(names[0], "return 1", 2, 3), pr.call(names[1], "x"), pr.eval("s", 4)]
