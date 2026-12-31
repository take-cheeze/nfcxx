# FLT_CONV's assumption broken: the program defines to_i on Float, so `(a * b).to_i` is a lookup of the boxed value, and
# a truncate of its own on another class, so truncate is one too (Float's is then the builtin behind the lookup).
class Float
  def to_i
    :mine
  end
end

class V
  def truncate
    :v
  end
end

def f(a, b)
  (a * b).to_i
end

def g(a, b)
  (a + b).truncate
end

[f(1.5, 2.0), f(2, 3), g(1.5, 1.0), g(1, 2), V.new.truncate, 2.5.to_i]
