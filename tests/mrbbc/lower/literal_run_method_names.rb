# Method names as Symbol literals in a run of four or more literals (the arguments of one call): each is the Symbol of the
# method of that name, where the method is otherwise only defined and called.
class LrmP
  def lrm_a; :pa; end
  def lrm_b; :pb; end
  def lrm_c; :pc; end
  def lrm_d; :pd; end
end
class LrmK < LrmP
  def lrm_a; :a; end
  def lrm_b; :b; end
  def lrm_c; :c; end
  def lrm_d; :d; end
  def go; [lrm_a(), lrm_b(), lrm_c(), lrm_d()]; end
end
before = LrmK.new.go
LrmK.remove_method(:lrm_a, :lrm_b, :lrm_c, :lrm_d)
[before, LrmK.new.go, LrmK.new.lrm_a]
