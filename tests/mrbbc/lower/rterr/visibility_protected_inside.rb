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
