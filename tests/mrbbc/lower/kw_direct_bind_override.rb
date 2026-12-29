# Break-assumption test: wrong arity or unknown keyword on a proven receiver must still raise ArgumentError,
# and a module-defined initialize/method must not be bypassed by prepend/extend.
module OverrideInit
  def initialize(attrs)
    @id = "mod:#{attrs[:id]}"
  end
end

class ModField
  prepend OverrideInit
  attr_reader :id

  def initialize(attrs)
    @id = attrs[:id]
  end

  def only_two(a, b)
    [a, b]
  end
end

f = ModField.new(id: "x")
err = nil
begin
  f.only_two(a: 1)
rescue ArgumentError => e
  err = e.class.to_s
end
[f.id, err]
