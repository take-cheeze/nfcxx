# Float#to_i's short way in mrbbc_send0 (a value far inside an int64) and what it leaves to the full conversion: the
# large values (a Bignum), NaN and the infinities (FloatDomainError); a program's own to_i of another class is not it.
class Box
  def to_i = 7
end
vals = [0.0, -0.0, 0.5, -0.5, 1.9, -1.9, 63.999, -64.001, 1e10 + 0.7, -1e10 - 0.7, 3.9e18, -3.9e18, 4.0e18, -4.0e18,
        9.3e18, -9.3e18, 1e30, -1e30, 2.0**62, 2.0**63, -(2.0**63)]
p vals.map { |f| f.to_i }
p [0.0 / 0.0, 1.0 / 0.0, -1.0 / 0.0].map { |f| (f.to_i rescue $!.class) }
p [Box.new.to_i, 12.to_i, nil.to_i, "42x".to_i, (2**70).to_i]
x = 0
i = 0.25
while i < 200.0
  x += (i * 1.5).to_i & 63
  i += 0.75
end
p x
