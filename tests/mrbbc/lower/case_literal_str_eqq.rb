# A program's own String#===: a `when` of a String literal calls it (CASE_LIT is off).
class String
  def ===(other)
    other == 2
  end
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
