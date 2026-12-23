# An === of a module that Symbol includes, which Symbol's own hides: CASE_LIT does not follow a module's ===, so it is off.
module Loose
  def ===(other)
    other == 2
  end
end

class Symbol
  include Loose
end

def pick(v)
  case v
  when :a then 1
  when "a" then 2
  when 1 then 3
  when nil then 4
  else 5
  end
end

[[:a, :b, "a", "b", 1, 2, 1.0, nil, true].map { |v| pick(v) }, [:a, :b, 1].map { |v| v == :a }]
