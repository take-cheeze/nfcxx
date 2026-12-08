# respond_to? asks the program's respond_to_missing? (the name as a Symbol, include_all) when no method answers, here of a
# reopened builtin class
class Hash
  def respond_to_missing?(name, include_private = false)
    name == :zz || (include_private && name == :yy)
  end
end
[{}.respond_to?(:string), {}.respond_to?(:zz), {}.respond_to?(:yy), {}.respond_to?(:yy, true)]
