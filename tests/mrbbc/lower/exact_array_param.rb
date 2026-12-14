# A parameter's Array is not proved exact: push keeps the dispatch.
def add(list, x)
  list.push(x)
  list << x
end
add([1], 2)
