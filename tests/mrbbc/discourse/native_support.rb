# Native boundary adapters: avoid reopening core classes and expose only the dependencies used by the copied methods.
class FixtureQuery
  def initialize(value)
    @value = value
  end
  def blank?
    @value.nil? || @value.empty? || /\A[[:space:]]*\z/.match?(@value)
  end
  def split(separator)
    @value.split(separator)
  end
end
class FixtureSet
  def initialize(values)
    @values = values
  end
  def include?(value)
    @values.include?(value)
  end
end
class FixtureUri
  def initialize(path)
    @path = path
  end
  def path
    @path
  end
end
def fixture_query(input)
  FixtureQuery.new(input)
end
