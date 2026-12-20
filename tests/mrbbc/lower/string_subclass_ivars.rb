class Buf < String
  def initialize(str = "")
    @safe = true
    @n = 0
    super
  end

  def safe?
    @safe
  end

  def to_s
    self
  end

  def +(other)
    dup.concat(other)
  end

  def concat(value)
    @n += 1
    @safe = false unless value.is_a?(Buf)
    super(value)
  end
  alias_method :<<, :concat

  def [](*args)
    return super(*args) unless args.first.is_a?(Integer)
    got = super
    got.nil? ? nil : Buf.new(got)
  end

  def count_n
    @n
  end

  def to_str
    self
  end
end

class Plain < Buf
  def initialize(x)
    super(x.to_s)
    @plain = true
  end
end

b = Buf.new("<b>")
r = []
r << b.safe? << b.count_n << b.to_s.equal?(b)
c = b + "x"
r << c.class.to_s << c << c.safe? << b.safe? << b.count_n << c.count_n
b << Buf.new("y")
r << b << b.safe? << b.count_n
r << b[0].class.to_s << b[0] << b[0, 2].class.to_s << b[1..2]
r << b.instance_variables << b.instance_variable_get(:@n) << b.instance_variable_defined?(:@safe)
p1 = Plain.new(42)
r << p1.class.to_s << p1 << p1.safe? << p1.instance_variables << p1.is_a?(Buf) << p1.is_a?(String)
d = p1.dup
d.instance_variable_set(:@safe, :changed)
r << d.safe? << p1.safe? << d.class.to_s << d.instance_variable_get(:@plain)
k = p1.clone
r << k.class.to_s << k.frozen? << p1.freeze.clone.frozen? << p1.dup.frozen?
begin
  p1 << "z"
rescue => e
  r << e.class.to_s
end
r << b.respond_to?(:safe?) << "q".respond_to?(:safe?) << ("#{b}!") << ("a" + b) << ("a" << b).class.to_s
r << [b, "<b>y"].uniq.size << { b => 1 }["<b>y"] << (b <=> "<b>y") << (b == "<b>y") << ("<b>y" == b) << b.eql?("<b>y")
r << b.hash.==("<b>y".hash) << [b].include?("<b>y") << ["<b>y"].include?(b) << ["<b>y"].index(b)
r << b.length << b.bytes.size << b.chars.first << b.upcase << b.to_sym << b.to_str.class.to_s
r << b.sub("y", "z").class.to_s << b.center(9, "*") << b.start_with?("<b") << b.index("y") << b.split("b").size
r << (b =~ /y/) << b.match?(/y/) << b.tr("<>", "[]") << b * 2 << b % [] << b.freeze.frozen?
r
