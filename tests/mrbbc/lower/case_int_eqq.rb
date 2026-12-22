# case/when of Integers: small ones compare in place, any other operand goes through ===.
class EqAny
  def ==(other)
    other == 3
  end
end

CODE_A = 1
CODE_B = -7

def pick(v)
  case v
  when CODE_A then :a
  when CODE_B then :b
  when 3 then :three
  when 2.5 then :float
  when Integer then :int
  when "s" then :str
  when nil then :nil
  else :other
  end
end

[1, -7, 3, 1.0, 3.0, 2.5, 4, 1 << 70, 4611686018427387904, "s", nil, true, :sym, EqAny.new].map { |v| pick(v) }
