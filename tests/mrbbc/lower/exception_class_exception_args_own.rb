class CoTwo < StandardError
  attr_reader :a, :b

  def initialize(a, b)
    @a = a
    @b = b
    super("#{a}-#{b}")
  end
end

class CoOpt < StandardError
  def initialize(a = 1, b = 2, c = 3)
    super("#{a}#{b}#{c}")
  end
end

class CoPlain < StandardError; end

class CoOwn < StandardError
  def self.exception(*args) = new("own#{args.size}")
end

def cx_seen
  yield
rescue ArgumentError => e
  [e.class, e.message]
end

t = CoTwo.exception(1, 2)
pl = CoPlain.new("p")
r = [t.class, t.message, t.a, t.b, CoOpt.exception.message, CoOpt.exception(7).message, CoOpt.exception(7, 8).message,
 CoOpt.exception(7, 8, 9).message, cx_seen { CoTwo.exception(1) }, cx_seen { CoTwo.exception(1, 2, 3) },
 cx_seen { CoPlain.exception(1, 2) }, cx_seen { pl.exception(1, 2) }, cx_seen { pl.exception("a", "b", "c") },
 pl.exception("z").message, CoOwn.exception(1, 2).message, CoOwn.exception(1, 2, 3).message,
 cx_seen { ArgumentError.exception("x", "y") }, CoPlain.exception("m").message, CoTwo.exception(3, 4) == CoTwo.new(3, 4)]
r
