# A define_method whose block captures a local of its maker, called many times: the block's count stays where its definition left it
# (the calls release what they count), so the verifier build counts it exactly (RT_CFLAGS verifier run).
class A
  def self.make(k)
    define_method(:add) { |v| v + k }
  end
end
A.make(3)
a = A.new
s = 0
i = 0
while i < 300
  s = a.add(i)
  i += 1
end
s
