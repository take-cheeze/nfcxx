# A send of a name the program defines on one class and a builtin answers on others: the program's method when the
# receiver has it, else the builtin (under --shared-dispatch, mrbbc_find_and_call_nb runs it with NB_SEND0), and a return
# out of a captured block passing through such a send.
class Box
  def initialize(items)
    @items = items
  end

  def size
    @items.size * 10
  end

  def to_s
    "Box(#{@items.join(',')})"
  end

  def each_item(pr)
    @items.each { |i| pr.call(i) }
    :done
  end
end

def sizes(objs)
  objs.map { |o| o.size }
end

def strs(objs)
  objs.map { |o| o.to_s }
end

def capture(&b)
  b
end

def first_big(box, limit)
  check = capture { |x| return [:big, x] if x > limit }
  box.each_item(check)
  box.size
end

objs = [Box.new([1, 2]), [1, 2, 3], "abcd", { a: 1 }]
[sizes(objs), strs(objs), first_big(Box.new([1, 5, 9]), 4), first_big(Box.new([1, 2]), 4)]
