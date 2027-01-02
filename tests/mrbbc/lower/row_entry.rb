# ROW_ENTRY: a row's callee that sends its parameters, lowered again with the predicted Symbols. What must keep the send as it
# was: a parameter the body writes, a block or a rescue in the body, a singleton method, a method defined again, a subclass, a
# call of the callee from elsewhere, a row of a wrong arity, and TABLE's own [] of another value.
class M
  TABLE = []
  def self.add(i, row)
    TABLE[i] = row
  end
  add(0, [:plain, :one, :two])
  add(1, [:writes, :one, :two])
  add(2, [:blocks, :one])
  add(3, [:rescues, :boom])
  add(4, [:plain, :one, :argy])
  add(5, [:plain, :one])
  add(6, [:early, :one])
  add(7, [:plain, :missing_one, :two])

  # what the evaluator must give up on without hanging: a table that holds itself, a huge repeat, a long loop
  SELF = []
  SELF << SELF
  SELF.include?(SELF)
  BIG = [0] * 100_000
  (1 << 30).times { |x, y = 1| x } if TABLE.empty?

  attr_reader :log

  def initialize
    @log = []
  end

  def one
    @log << :one
  end

  def two
    @log << :two
  end

  def argy(x)
    @log << x
  end

  def boom
    raise ArgumentError, "boom"
  end

  def plain(a, b)
    send(a)
    send(b)
    @log.size
  end

  def writes(a, b)
    a = :two
    b = :one
    send(a)
    send(b)
    @log.size
  end

  def blocks(a)
    [1, 2].each { send(a) }
    @log.size
  end

  def rescues(a)
    send(a)
  rescue ArgumentError => e
    a = :one
    send(a)
    e.message
  end

  def early(a)
    return send(a).size
  end

  def run(i)
    send(*TABLE[i])
  end

  def try(i)
    run(i)
  rescue StandardError => e
    e.instance_of?(NoMethodError) ? e.class.to_s : "#{e.class}: #{e.message}"
  end
end

class N < M
  def one
    @log << :n_one
  end
end

m = M.new
8.times { |i| p [i, m.try(i)] }
p m.log
n = N.new
8.times { |i| p [i, n.try(i)] }
p n.log
p m.plain(:two, :one), m.log.last(2)
def m.two
  @log << :single
end
p m.try(0), m.log.last(2)
class M
  def one
    @log << :again
  end
end
p m.try(0), n.try(0), m.log.last(2), n.log.last(2)
M::TABLE[0][1] = :two
M::TABLE[2][0] = :early
p m.try(0), m.try(2), m.log.last(4)
0
