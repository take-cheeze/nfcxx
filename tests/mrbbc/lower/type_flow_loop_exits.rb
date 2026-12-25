# TYPE_FLOW: a `next` or a `break` of a plain loop keeps what is proved of the locals; one that leaves an ensure does not
class Item
  def initialize(n) = @n = n
  def n = @n
  def size = @n * 10
end
class Scan
  def initialize
    @items = [Item.new(1), Item.new(2), Item.new(3)]
    @list = [4, 5, 6]
  end
  def odd_sum
    xs = @list
    i = 0
    sum = 0
    while i < xs.size
      v = xs[i]
      i += 1
      next if v.even?
      sum += v
      break if sum > 100
    end
    [sum, i, xs.size]
  end
  def through_ensure
    x = 1
    i = 0
    while i < 3
      i += 1
      begin
        next if i == 1
        break if i == 3
      ensure
        x = i == 1 ? "one" : [i]
      end
    end
    [x.size, x.class]
  end
  def rescued
    x = [1, 2]
    i = 0
    while i < 4
      i += 1
      next if i == 2
      begin
        raise "odd" if i.odd?
      rescue => e
        x = e.message
      end
      break if i == 3
    end
    [x.size, i]
  end
  def nested
    out = []
    i = 0
    while i < 3
      i += 1
      j = 0
      while true
        j += 1
        next if j < i
        break
      end
      out << j
    end
    out << @items.size << @items[0].size
  end
end
s = Scan.new
[s.odd_sum, s.through_ensure, s.rescued, s.nested]
