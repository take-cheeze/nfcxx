# UNPACK_KINDS: multiple assignment from array literals and constant arrays, with each assumption broken
PAIR = [10, 20].freeze
ONE = [7].freeze
OPEN = [1, 2]
OPEN[1] = "s"

class H
  attr_reader :v

  def lit
    @a, @b = [1, 2.5]
  end

  def frozen
    @c, @d = PAIR
  end

  def past
    @e, @f, @g = ONE
  end

  def open
    @h, @i = OPEN
  end

  def changed
    arr = [1, 2]
    o = arr
    o[1] = "x"
    @j, @k = arr
  end

  def by_block
    arr = [1, 2]
    set = -> { arr[0] = nil }
    set.call
    @l, @m = arr
  end

  def pick(f)
    @n, @o = f ? PAIR : [3.5, "y"]
  end

  def sums
    [@a + 1, @b + 1.0, @c + @d, @e + 1, @f, @g, @h + 1, @i + "!", @j + 1, @k + "!", @l, @m + 1]
  end
end

h = H.new
h.lit
h.frozen
h.past
h.open
h.changed
h.by_block
p h.sums
p h.pick(true)
p h.pick(false)
p :done
