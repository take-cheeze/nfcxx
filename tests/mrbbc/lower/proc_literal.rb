# proc { } (Kernel#proc of a literal block): the block as a value, called later; a return in it leaves its method
def make(k)
  proc { |a, b = 2| [k, a, b] }
end
def finder(xs)
  check = proc { |x| return x if x > 2 }
  xs.each { |x| check.call(x) }
  :none
end
pr = make(1)
r = [pr.call(5), pr.call(5, 6), pr.call([7, 8]), finder([1, 3, 5]), finder([1]), proc { :done }.call]
r
