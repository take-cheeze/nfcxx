# A program's own Integer#===: a case of Integers calls it.
class Integer
  def ===(other)
    self + 1 == other
  end
end

def pick(v)
  case v
  when 1 then :one
  when 2 then :two
  else :none
  end
end

[1, 2, 3].map { |v| pick(v) }
