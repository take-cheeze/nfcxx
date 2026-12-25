# a class of Struct with no members of its own makes Struct classes (Faraday's `RequestOptions = Options.new(:a, :b) do ... end`)
class Options < Struct
  def self.from(value) = value ? new.update(value) : new
  def self.made = @made ||= []
  def self.inherited(sub)
    super
    Options.made << sub.class
  end
  def update(hash)
    hash.each { |k, v| self[k] = v }
    self
  end
  def total = values.compact.size
end
Req = Options.new(:proxy, :bind, :timeout) do
  def []=(key, value)
    key == :proxy ? super(key, "proxy:#{value}") : super
  end
  def timeout? = timeout.is_a?(Integer)
end
class Conn < Options.new(:url, :request)
  def request = self[:request] ||= Req.new
end
r = Req.from({ proxy: 1, timeout: 3 })
p r, r.proxy, r.timeout?, r.total, Req.members, Req.superclass, Req.name
p Req.new(1, 2).to_a, Req.new.bind, r.is_a?(Options), r.is_a?(Struct), Options.made.size
p Conn.superclass.superclass, Conn.new("u").request.class, Conn.members
begin
  Req.new(1, 2, 3, 4)
rescue ArgumentError => e
  puts e.message
end
K = Options.new(:a, keyword_init: true)
p K.new(a: 4).a, Req.new(1) == Req.new(1)
module Far
  class Opts < Struct
    def kind = :far
  end
end
module Near
  class Opts # another class of the same name: its new makes instances
    def initialize(*args) = @args = args
    attr_reader :args
  end
  O = Opts.new(:a, :b)
  F = Far::Opts.new(:name, :size2) do
    remove_method :name
    def name = self[:name] ||= "default"
  end
end
p Near::O.args, Near::F.new.name, Near::F.new("x").kind, Near::F.superclass
