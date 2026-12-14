# A program def of push (on any class) makes the name not the builtin's alone: the literal's push keeps the dispatch.
class Bag
  def push(x)
    x * 10
  end
end
a = [1]
[a.push(2), a << 3, Bag.new.push(4)]
