# to_str of a String subclass is a plain String; sub and gsub with a splat (ActiveSupport::SafeBuffer)
class Buf < String
  def to_s = self
  def gsub(*args, &block)
    if block
      to_str.gsub(*args) { |*params| block.call(*params) }
    else
      to_str.gsub(*args)
    end
  end
  def sub!(*args, &block) = "x"
end
b = Buf.new("a b c")
p b.to_str.class, b.to_str.instance_of?(String), String.new(b).class, b.to_sym
p b.gsub(" ", "-"), b.gsub(" ", "-").class, b.gsub(/ /) { "+" }, b.gsub(/ /, " " => "_")
p b.dup.gsub("a", "z").class, (b + "x").class, "#{b}".class, b.itself.class
def con(x) = String.try_convert(x)
p con(b).class
[b].each { |x| p x.to_str.gsub(" ", "") }
m = :to_str; p b.send(m).class, [b].map(&:to_str).first.class
class Tub; def sub(x) = 1; def gsub!(x) = 2; end
def each_way(s, *args, &blk) = [s.sub(*args, &blk), s.gsub(*args, &blk), s.dup.sub!(*args, &blk), s.dup.gsub!(*args, &blk)]
p each_way("aXbXc", "X", "-"), each_way("aXbXc", /X/) { |m| m.downcase }, each_way("abc", "X", "-")
begin; each_way("aXb".freeze, "X", "-"); "aXb".freeze.sub!(*["X", "-"]); rescue FrozenError; p :frozen; end
