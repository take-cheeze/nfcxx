class VisibilityConditional
  if 1 < 2
    private
  else
    public
  end
  def value
    3
  end
  public :value
end
VisibilityConditional.new.value
