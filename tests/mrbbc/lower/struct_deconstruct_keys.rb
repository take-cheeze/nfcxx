# deconstruct_keys of a Struct or Data gives the keys asked for, up to the first that names no member.
S = Struct.new(:a, :b, :c)
D = Data.define(:x, :y)
s = S.new(1, 2, 3)
d = D.new(x: 1, y: 2)
r = case s
    in {a:, b:} then [a, b]
    end
q = case s
    in {a: 1, zz:} then 1
    else 2
    end
w = case d
    in {x: 1, y:} then y
    end
errs = [1, [nil], [[1]], [:a, nil], [:a, Object.new]].map { |k| begin; s.deconstruct_keys(k); rescue TypeError => x; x.message.sub(/#<Object.*>/, "obj"); end }
ks = [[:a], nil, [], [:a, :zz, :b], [:zz], [:a, :b, :c, :a], [:b, :a], [:a, :a], ["a", :b], [:b, 1, -1], [:a, 5, :b], [:a, -4, :b], [1.5]]
dk = [[:x], [:x, :zz], [0], ["x"], nil, [:x, :y, :x], [:y, 1]]
[ks.map { |k| s.deconstruct_keys(k).to_a }, dk.map { |k| d.deconstruct_keys(k).to_a }, r, q, w, errs]
