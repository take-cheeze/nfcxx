module Mergeable
  def deep_twice
    self.size * 2
  end
end

class Hash
  include Mergeable
end

class Array
  include Mergeable
end

[{a: 1, b: 2}.deep_twice, Hash.include?(Mergeable), Array.include?(Mergeable)]
