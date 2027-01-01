# `class << obj` in a class body leaves the constants of the class readable after it, in a program that names remove_const
# no-const-final
class Gone; end
Object.send(:remove_const, :Gone)
class Names
  module Temp
    MAKER = Object.new
    class << MAKER
      MOST = 36
      def next = MOST
    end
    MAKER.freeze
    private_constant :MAKER
    LAST = MAKER.next + 1
    def self.create(b) = b + MAKER.next.to_s
  end
  class Set
    Config = Struct.new(:a)
    helper = Module.new
    class << helper
      def url = "u"
    end
    DEFAULT = Config.new(1)
    HELP = helper
    def initialize(config = DEFAULT.dup) = @config = config
    def a = [@config.a, HELP.url]
  end
end
p Names::Temp.create("a"), Names::Temp::LAST, Names::Set.new.a
p Object.const_get(["Na", "mes"].join)::Temp.create("b")
