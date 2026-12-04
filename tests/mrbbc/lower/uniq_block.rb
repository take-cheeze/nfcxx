# Array#uniq and uniq! with a block (the first element of each key, eql? keys), and uniq! without one (nil when nothing goes)
r = []
r << [1, 2, 3, 4, 5, 6].uniq { |x| x % 3 }
r << ["a", "B", "b", "A", "c"].uniq { |s| s.downcase }
a = [3, 1, 4, 1, 5, 9, 2, 6, 5, 3]
r << a.uniq! << a
b = [1, 2, 3]
r << b.uniq! << b
c = [[1, :a], [2, :b], [1, :c], [3, :a]]
r << c.uniq! { |k, _| k } << c
d = [1, 2, 3]
r << d.uniq! { |x| x } << d
e = [1, 1.0, 2]
r << e.uniq { |x| x }
objs = [Object.new, Object.new]
lists = [objs[0], objs[1], objs[0]]
lists.uniq! { |o| o.object_id }
r << lists.size
r
