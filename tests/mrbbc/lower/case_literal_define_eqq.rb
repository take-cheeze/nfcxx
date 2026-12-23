# An === made by define_method: a `when` of a Symbol literal calls it (CASE_LIT is off).
class Symbol
  define_method(:===) { |other| other == 2 }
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
