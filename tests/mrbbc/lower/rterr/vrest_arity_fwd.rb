# the forwarding call of a rest parameter that is not made (vrest_plan) is checked as any splat call: too many for the target
def target(x, y) = x + y
def wrap(*a, &b) = target(*a, &b)
wrap(1, 2)
wrap(1, 2, 3)
