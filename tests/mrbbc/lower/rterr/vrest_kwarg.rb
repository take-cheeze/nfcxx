# keyword parameters with a rest parameter that is not made (vrest_plan): a required keyword that is missing
def kw(*a, k:) = a.size + a[0] + k
kw(1, 2, k: 3)
kw(1, 2)
