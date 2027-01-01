# NUM_SHORT off (--no-num-short, num_short_off.flags): the programs of num_short_to_i.rb, every to_i the runtime's call.
class Fix
  def initialize(v) = @v = v
  def to_i = @v * 2 + 1
end
class S
  attr_reader :v
  def initialize(v) = @v = v
end
def conv(x) = x.to_i
def held(s) = s.v.to_i
def err(x)
  x.to_i
rescue FloatDomainError => e
  [e.class, e.message]
rescue NoMethodError => e
  e.class
end
big = 4611686018427387903
out = []
out << [conv(0), conv(7), conv(-7), conv(big), conv(-big - 1), conv(big + 1), conv(big * 4)]
out << [conv(0.0), conv(-0.0), conv(1.9), conv(-1.9), conv(0.5), conv(-0.5), conv(1e15), conv(-1e15), conv(3.9e18), conv(-3.9e18)]
out << [conv(4.0e18), conv(-4.0e18), conv(4.5e18), conv(-4.5e18)]
out << [conv("12"), conv("x"), conv(nil), conv(Fix.new(4)), conv("3.7")]
out << [err(Float::NAN), err(Float::INFINITY), err(-Float::INFINITY), err(:sym), err(true), err([1])]
out << [held(S.new(3)), held(S.new(3.99)), held(S.new(-3.99)), held(S.new("41")), held(S.new(Fix.new(1))), held(S.new(nil))]
x = 2.75
y = x.to_i
z = y.to_i
out << [x, y, z, x.to_i.equal?(2), (x * 2).to_i, (y * 2).to_i, [1.5, 2, "3"].map { |v| v.to_i }]
i = 0
acc = 0
while i < 40
  acc += (i % 3 == 0 ? i : i * 0.75).to_i
  i += 1
end
out << acc
out
