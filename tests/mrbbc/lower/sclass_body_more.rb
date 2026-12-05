# A class << self body with more than defs and accessors: constants of the singleton class (read by the body and by the
# methods lexically in it, also on a subclass, while the outer class's constants stay visible), literals and calls on other
# receivers, a block that does not use self, alias_method and alias of singleton methods, and protected and private with
# no arguments (the methods are called from inside, where mruby and CRuby agree).
class Registry
  BASE = 10
  class << self
    LIMIT = 3
    NAMES = %w[a b c].map { |s| s.upcase }
    PATTERN = /\A(\w+)@(\w+)\z/
    WIDTH = NAMES.size * LIMIT
    def limit = LIMIT + BASE
    def names = NAMES
    def parse(s)
      m = PATTERN.match(s)
      m ? [m[1], m[2]] : nil
    end
    alias_method :cap, :limit
    alias every names
    alias_method "width_of", :limit
    protected

    def hidden = 7
    private

    TABLE = { one: 1 }.freeze
    def secret = TABLE[:one] + hidden
    public

    def reveal = [secret, WIDTH]
  end

  def self.outer = BASE
end

class Sub < Registry
  class << self
    def own = limit * 2
  end
end

[Registry.limit, Registry.cap, Registry.every, Registry.parse("x@y"), Registry.parse("nope"), Registry.reveal, Registry.width_of, Sub.cap, Sub.limit, Sub.own, Registry.outer]
