class Forward
  def initialize
    @data = [2, 3, 4]
  end
  def each_peek(&blk)
    i = 0
    n = @data.size
    while i < n
      peek_step(i, &blk)
      i += 1
    end
  end
  def peek_step(i)
    yield @data[i]
  end
end
out = []
Forward.new.each_peek { |x| out << x }
out
