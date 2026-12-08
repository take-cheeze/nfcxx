# A protected method called with an explicit receiver from a method of its own class: allowed, as in CRuby and mruby 4.1
# (the pinned mruby 4.0 raises NoMethodError, so the .want is 4.1's and CRuby's value). rterr/visibility_protected is a
# call from outside, still refused.
class VisibilityProtectedInside
  def compare(other)
    other.value
  end
  protected
  def value
    1
  end
end
VisibilityProtectedInside.new.compare(VisibilityProtectedInside.new)
