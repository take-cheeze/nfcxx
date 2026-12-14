# ARG_SHAPES: a break out of a literal block of a direct self call returns the break's value from that call.
class ArgShapeBreak
  def each_of(list)
    list.each { |x| yield x }
    :done
  end

  def find_two
    each_of([1, 2, 3]) { |x| break x * 10 if x == 2 }
  end

  def find_none
    each_of([1, 3]) { |x| break x * 10 if x == 2 }
  end

  def run
    [find_two, find_none].inspect
  end
end

ArgShapeBreak.new.run
