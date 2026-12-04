# A method of a reopened core class: a self call of a name the program does not define is the core method of self
# (optcarrot's VM shims: Integer#[] by >>, String#sum by each_byte)
class Integer
  def bit(i)
    (self >> i) & 1
  end

  def twice_abs
    abs * 2
  end
end

class String
  def byte_total(n = 16)
    total = 0
    each_byte { |b| total += b }
    n <= 0 ? total : total & ((1 << n) - 1)
  end

  def shout
    upcase + "!"
  end
end

class Array
  def second
    self[1]
  end

  def total_size
    size + map { |x| x * 2 }.size
  end
end

[5.bit(0), 5.bit(1), 5.bit(2), -3.twice_abs, "ab".byte_total, "xyz".byte_total(4), "hi".shout, [7, 8].second, [1, 2, 3].total_size]
