# A parameter passed on to a method that reads it by index, in a body the array-argument scan then gives up on (yield).
def take(a) = a[0] + a[1]

def pass_on(x)
  v = take(x)
  v + yield
end

pass_on([1, 2]) { 10 } + pass_on([3, 4]) { 20 }
