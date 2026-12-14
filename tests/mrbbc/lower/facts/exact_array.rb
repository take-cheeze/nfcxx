class Bag
end
bag = Bag.new
bag.push(1)
a = [1]
a.push(2)
b = a
b << 3
def add(list, x)
  list.push(x)
end
add([1], 2)
