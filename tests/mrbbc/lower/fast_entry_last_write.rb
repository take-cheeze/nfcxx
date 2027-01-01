# FE_LAST_WRITE: fast code that writes keeps no undo entry for a write past which no way through the code leaves. Where it
# does leave after a write (a Float to add, a comparison of one, a second push past the room, a call it makes that leaves, a
# loop's next round), the entry is there, and the method's own code does each write once.
class Box
  attr_reader :n, :log

  def initialize
    @n = 0
    @log = []
    @a = [0, 0, 0]
  end

  # (the only write is the last: no entry)
  def add(v)
    @log << v
  end

  # (a write, then a way that leaves: the entry stays)
  def count(v)
    @n += 1
    v > 0
  end

  # (the item's write has an entry, for the addition after it)
  def put(i, v)
    @a[i] = v
    @a[i] + 1
  end

  # (a write before a call that writes and may leave)
  def both(v)
    @n += 1
    add(v)
    @n += v
  end

  # (a loop: a write of one round is before the next round's ways out)
  def sum(a)
    i = 0
    while i < a.size
      @n += a[i]
      i += 1
    end
    @n
  end

  # (two writes in a row, the last one after every way out)
  def two(v)
    @a[0] = v
    @log << v
  end

  def items = @a
end

def drive(b, k)
  r = []
  r << b.add(k).size
  r << b.count(k)
  r << b.count(k + 0.5)
  r << b.put(1, k)
  r << b.put(2, k + 0.25)
  r << b.both(k)
  r << b.both(1.5)
  r << b.sum([1, 2, k])
  r << b.sum([1, 2.5, k])
  r << b.two(k).size
  r << b.two(k * 1.5).size
  r << b.n
  r
end

b = Box.new
out = []
40.times { |k| out << drive(b, k) }
[out.last(3), b.n, b.log.size, b.log.sum, b.items]
