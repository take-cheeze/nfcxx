# PARAM_FACTS and ELEM_FACTS: an instance of proven class whose class inherits from Array, String, Hash or an exception is no
# object of the plain kind. Its readers are not read from an object's layout (class_is_object).
class L < Array
  attr_accessor :tag
  def initialize = (super; @tag = 1)
end
class E < StandardError
  attr_accessor :code
  def initialize(c) = (super("e"); @code = c)
end
class S < String
  attr_accessor :note
end
class H < Hash
  attr_accessor :label
end
def use
  l = L.new
  l.tag = 5
  l << 1 << 2
  e = E.new(7)
  s = S.new("abc")
  s.note = 9
  h = H.new
  h.label = 3
  [l.tag, l.size, e.code, e.message, s.note, s.size, h.label, h.size]
end
p use
x = [L.new, L.new]
x[0].tag = 8
p x[0].tag, x[1].tag
x[1].tag
