class Forward
  def run(&blk)
    i = 0
    n = [1, 2, 3].size
    while i < n
      step(i, &blk)
      i += 1
    end
  end
  def step(i)
    yield i
  end
end
def leave
  Forward.new.run { |i| return i + 10 if i == 1 }
  99
end
[Forward.new.run { |i| break 42 if i == 1 }, leave]
