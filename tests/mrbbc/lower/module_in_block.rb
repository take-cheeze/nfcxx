# A `module` in a block (a File.open-style block with rescue, an each, a Class.new or class_eval block) is a module of the
# block's lexical scope (its cref), not of the block's self, as CRuby's; its body runs with self the module.
def with_io = yield(:io)
with_io do |io|
  raise IOError
rescue IOError
  module PathAttr
    attr_reader :path
    def self.set_path(obj, path)
      obj.extend(self).instance_variable_set(:@path, path)
    end
  end
end
[1].each do
  module Counted
    COUNT = 3
    def self.who = to_s
  end
end
module Outer
  class Inner
    [1].each do
      module InClassBlock
        def self.where = to_s
        class_in = 1
      end
    end
    Class.new do
      module InNewBlock; end
    end
    class_eval do
      module InEval
        X = 1
      end
      module InEval
        Y = 2
      end
    end
  end
end
o = Object.new
PathAttr.set_path(o, "p")
r = [o.path, PathAttr.name, Counted.who, Counted::COUNT, Outer::Inner::InClassBlock.where,
     Outer::Inner.const_defined?(:InNewBlock, false), Outer::Inner::InEval::X + Outer::Inner::InEval::Y,
     Object.const_defined?(:InClassBlock), Outer::Inner::InEval.name]
r
