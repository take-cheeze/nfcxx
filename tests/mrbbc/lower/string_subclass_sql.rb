module Preds
  def eq(other)
    "#{self} = #{other}"
  end
end

class Frag
  attr_reader :parts
  def initialize(parts)
    @parts = parts
  end
end

class SqlLit < String
  include Preds
  include Comparable
  attr_reader :retryable

  def initialize(string, retryable: false)
    @retryable = retryable
    super(string)
  end

  def encode_with(coder)
    coder << self.to_s
  end

  def +(other)
    raise ArgumentError, "Expected node" unless other.is_a?(SqlLit)
    Frag.new([self, other])
  end
end

class Inq < String
  def method_missing(name, *args)
    if name.to_s.end_with?("?")
      self == name.to_s[0..-2]
    else
      super
    end
  end

  def respond_to_missing?(name, include_private = false)
    name.to_s.end_with?("?") || super
  end
end

a = SqlLit.new("id", retryable: true)
b = SqlLit.new("name")
r = []
r << a.retryable << b.retryable << a.eq(1) << a.eq(b) << (a + b).class.to_s << (a + b).parts.map(&:to_s)
begin
  a + "x"
rescue ArgumentError => e
  r << e.message
end
coder = []
a.encode_with(coder)
r << coder << a.to_s.class.to_s << a.is_a?(Comparable) << (a < b) << (a <=> b) << [b, a].sort.map(&:to_s) << a.between?(a, b)
r << a.eql?("id") << ("id" == a) << a.equal?(a) << (a == SqlLit.new("id")) << { a => 1 }[SqlLit.new("id")]
e = Inq.new("production")
r << e.production? << e.development? << e.respond_to?(:test?) << e.respond_to?(:upcase) << e.size
begin
  e.bogus
rescue NoMethodError => x
  r << x.class.to_s
end
r << [a, b].map(&:class).map(&:to_s) << [a, b].join(",") << [a, "z"].join("-") << "#{a}:#{b}" << a.frozen? << a.hash.class.to_s
r << (case a when "id" then 1 else 2 end) << (case a when SqlLit then 3 else 4 end) << (case "id" when SqlLit then 5 else 6 end)
r << a.dup.retryable << a.equal?(a) << a.then { |s| s.upcase } << [a].include?("id") << a.start_with?("i")
r
