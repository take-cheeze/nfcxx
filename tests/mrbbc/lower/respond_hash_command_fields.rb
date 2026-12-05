before = [{}.respond_to?(:string), {}.respond_to?(:parameters), {}.respond_to?('string'), {}.respond_to?('parameters')]
class Hash
  def string
    'field'
  end
  def parameters
    [1]
  end
end
[before, {}.respond_to?(:string), {}.respond_to?(:parameters)]
