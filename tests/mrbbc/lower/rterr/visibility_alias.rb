class VisibilityPrivate
  private
  def value
    1
  end
  alias saved value
end
VisibilityPrivate.new.saved
