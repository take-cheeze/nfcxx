# One source evaluated in several anonymous modules: each has its own copy (anonymous_loader.rb's namespaces)
SOURCE = <<~RUBY
  require "json"
  module Tool
    LIMIT = 3
    @label = "[none]"
    class << self
      attr_accessor :label
    end
    def self.where = [__FILE__, __dir__]
    class Runner
      def run = [LIMIT, Tool.label]
    end
  end
  Tool::Runner.class_eval do
    def again = run
  end
RUBY

def load_copy
  space = Module.new
  space.module_eval(SOURCE, "/srv/tool.rb", 1)
  space.const_get(:Tool)
end

one = load_copy
two = load_copy
one.label = "[one]"
p one.equal?(two), one.label, two.label, one::Runner.new.run, two::Runner.new.again, one.where
p defined?(Tool)
if ARGV.first == "third"
  begin
    load_copy
  rescue NotImplementedError => e
    p e.class
  end
end
