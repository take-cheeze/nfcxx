class VisibilityReopen
  private
  def secret
    1
  end
  def self.class_value
    2
  end
end
class VisibilityReopen
  def public_value
    3
  end
end
[VisibilityReopen.new.public_value, VisibilityReopen.class_value]
