class VisibilityFrozenDefault
  def value
    7
  end
  freeze
  private
end
VisibilityFrozenDefault.new.value
