# A method that takes its array arguments as values (vargs) raises on an item: the error is the same as with the arrays.
def dist(p, q) = p[0] - q[0]
x = dist([3, 2], [1, 0])
dist([x, 2], [nil, 0])
