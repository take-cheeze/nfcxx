module EmptyMod
  def tag = "m"
end

class Plain
  include EmptyMod
  def id_tag = "plain:" + tag
end

class PlainSub < Plain
end

p1 = Plain.new
p2 = PlainSub.new
a = Array.new(3, 7)
h = Hash.new(42)
[p1.id_tag, p2.id_tag, a.size, a[2], h[:missing]]
