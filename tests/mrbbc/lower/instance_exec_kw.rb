# instance_exec with keyword arguments (mrbbc_instance_exec_kw; CRuby's run, the pinned mruby has no instance_exec): a block of
# keyword parameters takes them, any other block the hash as one more positional argument (an empty `**h` none), and a Method
# block (&obj.method(:m), Discourse's Service step) is called with them on its own receiver.
class Ctx
  def initialize(n)
    @n = n
  end

  def n = @n

  def run(**kw, &blk)
    instance_exec(**kw, &blk)
  end
end

class Step
  def call(a:, b: 2)
    [self.class, a, b]
  end
end

out = []
c = Ctx.new(7)
out << c.instance_exec(1, k: 2) { |a, k:| [n, a, k] }
out << c.instance_exec(k: 3) { |h| h }
out << c.instance_exec(5, k: 4, j: 6) { |a, **rest| [a, rest] }
empty = {}
out << c.instance_exec(**empty) { |*a| a }
h = { k: 8 }
out << c.instance_exec(**h) { |k: 0| [n, k] }
blk = proc { |x, y: :dy| [n, x, y] }
out << c.instance_exec(9, y: 10, &blk)
out << c.instance_exec(9, &blk)
out << c.run(k: 11) { |k:| [n, k] }
args = { a: 1 }
out << c.instance_exec(**args, &Step.new.method(:call))
out << c.instance_exec(a: 3, b: 4, &Step.new.method(:call))
out
