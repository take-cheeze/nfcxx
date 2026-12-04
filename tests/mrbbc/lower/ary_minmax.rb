# Array#minmax with no block: [min, max] by the blockless min's and max's comparisons. Equal elements keep the first
# (1 and 1.0), an empty Array gives [nil, nil], and the result is a new Array.
a = [3, 1, 2]
f = [2.5, -1, 7, 7.0, -1.0]
words = ["pear", "apple", "fig"]
syms = [:b, :a, :c]
m = a.minmax
m << 9
result = [a.minmax, f.minmax, words.minmax, syms.minmax, [].minmax, [5].minmax, [1, 1.0].minmax, [1.0, 1].minmax, a, m,
         [0.25, 0.5].minmax.frozen?]
result
