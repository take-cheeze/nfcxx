class SharedInitPositional
  attr_reader :value

  def initialize(value)
    @value = value
  end
end

class SharedInitKeyword
  attr_reader :value

  def initialize(value:)
    @value = value + 1
  end
end

[SharedInitPositional.new(*[20]).value, SharedInitKeyword.new(value: 20).value, String.new("ok")]
