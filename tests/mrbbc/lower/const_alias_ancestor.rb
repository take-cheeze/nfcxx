# A constant the program assigns, named as an ancestor (M2 = M then include M2; B = A then class K2 < B), holds a module or
# class under another name. A read of X through those ancestors finds the module's or class's X before the top-level one.
module M
  X = :m_x
end
X = :top_x
M2 = M
class K
  include M2
  def go; X; end
end
class A
  X = :a_x
end
B = A
class K2 < B
  def go; X; end
end
[K.new.go, K2.new.go]
