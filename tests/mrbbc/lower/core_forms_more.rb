# Core-value calls of forms mrbbc lowers by runtime functions (CRuby's run: the pinned mruby has no sample, no class_variable_*
# and gives rand(2.5) a Float): Array#sort!, Array#push(*ary), Array#sample / sample(n), Kernel#rand of self, Proc#call with
# keyword arguments, class_variable_get/set/defined? of a class and of self. The random calls are checked for what does not
# depend on the generator (membership, ranges, sizes).
out = []
a = [3, 1, 2]
out << a.sort!
out << a
w = %w[pear apple fig]
r = w.sort!
out << r.equal?(w) << w

groups = [1]
more = [2, 3]
out << groups.push(*more).dup
out << groups.push(0, *more).dup
groups.push(*groups)
out << groups.size
none = []
out << [4].push(*none)

pool = [10, 20, 30, 40]
50.times do
  x = pool.sample
  raise "sample #{x}" unless pool.include?(x)
  s = pool.sample(2)
  raise "sample(2) #{s}" unless s.size == 2 && s.uniq.size == 2 && s.all? { |e| pool.include?(e) }
end
out << pool.sample(10).sort
out << pool.sample(0)
out << [].sample << [].sample(3)

def roll
  v = rand(1000)
  raise "rand(1000) #{v}" unless v.is_a?(Integer) && v >= 0 && v < 1000
  v = rand(1..254)
  raise "rand(1..254) #{v}" unless v.is_a?(Integer) && v >= 1 && v <= 254
  v = rand(10...12)
  raise "rand(10...12) #{v}" unless v == 10 || v == 11
  f = rand
  raise "rand #{f}" unless f.is_a?(Float) && f >= 0 && f < 1
  v = rand(2.5)
  raise "rand(2.5) #{v}" unless v == 0 || v == 1
  rand(5..4)
end
20.times { roll }
out << roll

guard = ->(guardian:, extra: 1) { "#{guardian}/#{extra}" }
out << guard.call(guardian: :admin)
opts = { guardian: :mod, extra: 2 }
out << guard.call(**opts)
handler = proc { |name, password: nil| [name, password] }
out << handler.call("u", password: "pw")
both = lambda { |ctx, **kwargs| [ctx, kwargs] }
out << both.call(:c, **opts)
args = [1, 2]
event = proc { |*v, **kw| [v, kw] }
out << event.call(*args, **opts)

class Engine
  @@engines = []
  def self.add(e)
    class_variable_get(:@@engines) << e
    class_variable_set(:@@count, class_variable_get(:@@engines).size)
  end

  def self.count = class_variable_defined?(:@@count) ? class_variable_get("@@count") : 0
end
out << Engine.count
Engine.add(:a)
Engine.add(:b)
out << Engine.count
out << Engine.class_variable_get(:@@engines)
out << Engine.class_variable_defined?(:@@nope)
out << Engine.class_variable_set(:@@nope, 5)
out << Engine.class_variable_defined?("@@nope")
out
