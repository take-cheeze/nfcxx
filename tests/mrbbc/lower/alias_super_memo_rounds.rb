# um_plain_in's and owner_of's memos: a super in a method reached through an alias_method name asks, at every call, whether
# the entry is a module's def copied to the class and who owns the method. Rounds of calls through the alias and the name,
# with the class reopened, the alias made again and a module's method taken with define_method between them.
module AsmShared
  def tag(x) = "shared:#{x}"
end
class AsmBase
  def concat(x) = "base+#{x}"
  def tag(x) = "base:#{x}"
end
class AsmBuf < AsmBase
  def concat(x)
    "buf(" + super(x) + ")"
  end
  alias_method :<<, :concat
  alias_method :add, :concat
end
class AsmTagged < AsmBase
  define_method(:tag, AsmShared.instance_method(:tag))
  alias_method :label, :tag
end
def asm_round(out, b, t)
  3.times { |i| out << (b << i) << b.add(i) << b.concat(i) << t.tag(i) << t.label(i) }
end
out = []
b = AsmBuf.new
t = AsmTagged.new
asm_round(out, b, t)
class AsmBase
  def concat(x) = "BASE+#{x}"
end
asm_round(out, b, t)
class AsmBuf
  def concat(x)
    "buf2(" + super(x) + ")"
  end
end
asm_round(out, b, t)
class AsmBuf
  alias_method :<<, :concat
end
class AsmTagged
  def tag(x) = "own:" + super
end
asm_round(out, b, t)
out.join(",")
