# ARGV.extend(mod) (optparse's Arguable), the program's extend_object around it, and private_constant in a class << self body
module Arguable
  def options = @opts ||= "options of #{size}"
  def self.extend_object(obj)
    r = super
    p r.equal?(obj)
    obj.instance_eval { @opts = nil }
  end
end
module Loud
  def self.extended(obj) = puts("extended #{obj.class}")
  def loud = "loud"
end
ARGV << "a"
ARGV.extend(Arguable)
p ARGV.options, ARGV.class, ARGV.is_a?(Arguable), Arguable === ARGV, ARGV.is_a?(Array), ARGV.frozen?
p ARGV.respond_to?(:options), [1].respond_to?(:options), ARGV.size, ARGV, ARGV == ["a"], ARGV.instance_variable_get(:@opts)
ARGV.extend(Loud)
p ARGV.loud, ARGV.options, ARGV.dup.respond_to?(:loud), ARGV.first
ARGV << "b"
p ARGV.shift, ARGV.map(&:upcase), [*ARGV, "c"]
o = Object.new
o.extend(Arguable, Loud)
def o.size = 9
p o.options, o.loud
class Holder; extend Loud; end
p Holder.loud
begin
  3.extend(Loud)
rescue TypeError, NotImplementedError => e
  p e.class.ancestors.include?(Exception)
end

class Conn
  class << self
    KEYS = [:host, :port].freeze
    private_constant :KEYS
    OLD = 1
    deprecate_constant :OLD
    def keys = KEYS
  end
end
p Conn.keys
class Conn
  class << self
    begin
      private_constant :NOPE
    rescue NameError => e
      puts e.message
    end
  end
end
