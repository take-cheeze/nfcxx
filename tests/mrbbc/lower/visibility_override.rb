class VisibilityOverride
  def self.private
    7
  end
  private
  def value
    3
  end
end
VisibilityOverride.new.value
