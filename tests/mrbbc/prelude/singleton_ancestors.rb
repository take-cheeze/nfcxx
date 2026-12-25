# An object's singleton_class.ancestors: the modules that it extends come first; an allocated Set is an empty one
module Ma; end
module Mb; include Ma; end
module Mc; end
class Ca; include Comparable; end
o = Ca.new
o.extend(Mb)
o.extend(Mc)
a = o.singleton_class.ancestors
p a.size, a[1..]
p Ca.new.singleton_class.ancestors[1..]
a = Set[1, 2]
p a
s = Set.allocate
s.add(3)
p s
class S2 < Set; end
t = S2.allocate
t.add(1)
p t.size
