# call of a splat of arguments on a lambda and on the block parameter
def via_block(xs, &b) = b.call(*xs)
add = lambda { |a, b| a + b }
pr = lambda { |*a| a.reverse }
args = [3, 4]
[add.call(*args), pr.call(*[1, 2, 3]), pr.call(*[]), via_block([5, 6]) { |a, b| a * b }, [[1, pr.call(*{a: 1}.values_at(*[:a, :b]))]]]
