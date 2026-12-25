# TYPE_FLOW: every way an argument reaches a parameter
class A
  def tag = "A"
end
class B
  def tag = "B"
end
class T
  def one(v) = v.tag
  def two(v) = v.tag
  def three(v) = v.tag
  def four(v) = v.tag
  def five(v) = v.tag
  def six(v) = v.tag
  def seven(v, w) = [v.tag, w.tag]
  def old(v) = v.tag
  alias fresh old
  def eight(v)
    return v if v.tag == "A"
    B.new
  end
  def nine(v)
    [1].each { |i| return v }
    nil
  end
  def ten(v)
    v = B.new if v.tag == "A"
    v.tag
  end
  def eleven(v)
    [0].each { v = B.new }
    v.tag
  end
  def twelve(v) = v.tag
  def twelve(v) = "again #{v.tag}"
  def self.make(v) = new.one(v)
end
class U < T
  def two(v) = "U" + super
  def three(v) = "U" + super(B.new)
end
module M
  def mixed(v) = v.tag
end
class W
  include M
end
class X
  include M
  def mixed(v) = "X" + super
end
t = T.new
out = []
out << t.one(A.new) << T.make(B.new)
out << U.new.two(A.new) << t.two(B.new)
out << U.new.three(A.new) << t.three(A.new)
args = [B.new]
out << t.four(A.new) << t.four(*args)
out << t.five(A.new) << [B.new].map { |b| t.five(b) }
out << t.six(A.new)
[B.new].each { |b| out << t.six(b) }
out << t.seven(A.new, B.new)
out << t.old(A.new) << t.fresh(B.new)
out << t.eight(A.new).tag << t.eight(B.new).tag
out << t.nine(A.new).tag
out << t.ten(A.new) << t.eleven(A.new)
out << t.twelve(A.new)
out << W.new.mixed(A.new) << X.new.mixed(B.new)
out << [A.new, B.new].map(&:tag)
out
