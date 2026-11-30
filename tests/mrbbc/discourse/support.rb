# Narrow dependency adapters for URL-helper tests; these are not replacements for ActiveSupport or Set.
def fixture_query(input)
  input
end
class String
  def blank?
    empty? || /\A[[:space:]]*\z/.match?(self)
  end
end
class NilClass
  def blank?
    true
  end
end
class Array
  # The only Set operation exercised by the query filter is string membership.
  def to_set
    self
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
