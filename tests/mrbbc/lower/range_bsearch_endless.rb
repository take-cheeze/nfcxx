# Range#bsearch of an endless Integer range: the upper bound is found by doubling
a = (1..).bsearch { |k| k * k > 1000 }
b = (10..).bsearch { |k| k >= 10 }
c = (1..).bsearch { |k| 100 - k }
d = (0..).bsearch { |k| k * 3 >= 7 }
[a, b, c, d, (1..100).bsearch { |k| k >= 37 }]
