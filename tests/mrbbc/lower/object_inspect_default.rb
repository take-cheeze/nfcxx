class Plain; end
class WithIvars
  def initialize
    @a = 1
    @b = "x"
  end
end
class WithToS
  def to_s = "custom"
end
s = Plain.new.to_s
i = WithIvars.new.inspect
[s.start_with?("#<Plain:0x"), s.end_with?(">"), i.start_with?("#<WithIvars:0x"), i.end_with?(' @a=1, @b="x">'),
 WithToS.new.inspect.start_with?("#<WithToS:0x"), 1 <=> 2.5, 3 <=> 2.5, [1.4, 2.6].map(&:round)]
