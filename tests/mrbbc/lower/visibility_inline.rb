class VisibilityInline
  private def value
    5
  end
  public def read
    value
  end
end
VisibilityInline.new.read
