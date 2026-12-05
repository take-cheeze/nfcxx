# reduce of a receiver that is not Enumerable
n = 5
n.reduce(0) { |s, x| s + x }
