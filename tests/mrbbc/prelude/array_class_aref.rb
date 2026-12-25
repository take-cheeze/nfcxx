# Array[...] and [] of a subclass, with any number of arguments
class A3 < Array; end
p A3[1]
p A3[]
p A3[1, 2, 3]
p Array[1]
p Array[1, 2]
p A3[1, 2]
