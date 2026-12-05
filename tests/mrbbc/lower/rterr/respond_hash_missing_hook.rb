class Hash
  def respond_to_missing?(name, include_private = false)
    false
  end
end
{}.respond_to?(:string)
