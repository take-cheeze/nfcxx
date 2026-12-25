# A method short enough to be inlined at its call, with a loop: the loop jumps back, to a place before the jump.
class Box
  def number(value)
    value = value[0] while value.is_a?(Array)
    value || 0
  end

  def up_to(n)
    i = 0
    i += 3 while i < n
    i
  end

  def last_of(list)
    i = 0
    i += 1 until list[i].nil?
    i
  end

  def total(list)
    n = number([[4]])
    list.each { |v| n += number(v) }
    n
  end
end

box = Box.new
p box.number([[[7]]]), box.number(nil), box.number(5), box.number([])
p box.up_to(0), box.up_to(1), box.up_to(10)
p box.last_of([]), box.last_of([1, 2, 3])
p box.total([1, [2], [[3]], nil])
