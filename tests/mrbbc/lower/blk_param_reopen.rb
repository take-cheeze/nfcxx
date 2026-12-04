# A method with a block parameter defined on a builtin class (TDEF in a reopened Array): sort and sort! are the program's,
# normalising the caller's comparator to -1/0/1 (rpg-maker-clone's array_sort.rb), with a sorter of the program's below.
class Array
  def my_sort!(&cmp)
    i = 1
    while i < size
      j = i
      while j > 0 && (cmp ? cmp.call(self[j - 1], self[j]) : self[j - 1] <=> self[j]) > 0
        t = self[j]
        self[j] = self[j - 1]
        self[j - 1] = t
        j -= 1
      end
      i += 1
    end
    self
  end

  def sort(&block)
    $calls += 1
    return dup.my_sort! if block.nil?
    dup.my_sort! { |a, b| Sign.of(block.call(a, b)) }
  end

  def sort!(&block)
    $calls += 10
    return my_sort! if block.nil?
    my_sort! { |a, b| Sign.of(block.call(a, b)) }
  end
end

module Sign
  def self.of(v)
    return -1 if v < 0
    return 1 if v > 0
    0
  end
end

$calls = 0
xs = [5, 3, 9, 1]
ys = [4, 2, 6]
ys.sort! { |a, b| b - a }
[xs.sort, xs.sort { |a, b| (b - a) * 2 }, xs, ys, [7, 0].sort.size, $calls]
