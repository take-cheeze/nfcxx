# a method whose rest parameter is not made (vrest_plan) still checks its count: one short of the required and post ones
def ends(x, *a, y) = [x, a.size, a[0], y]
ends(1, 2)
ends(1)
