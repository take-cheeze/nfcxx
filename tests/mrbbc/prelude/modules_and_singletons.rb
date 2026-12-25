# frozen_string_literal: false

# prepend into an extended module, super into Class#subclasses, instance_method and owner of core and singleton methods, classes in `class << self`
class A; end
class B < A; end
class C2 < A; end
module Filt
  def subclasses
    super.reject { |k| k == B }
  end
end
class Class
  prepend Filt
end
p A.subclasses
module Outer
  module Esc
    def up(s) = s.upcase
  end
  module Ext
    def up(s) = "ext" + s.upcase
  end
  Esc.prepend Ext
end
class Cg
  extend Outer::Esc
end
p Cg.up("a")
Outer::Ext.module_eval do
  alias other_up up
end
p Cg.other_up("b")
p Outer::Ext.method_defined?(:up)
p A.instance_method(:system).owner, A.instance_method(:open).owner
begin
  A.instance_method(:nonesuch)
rescue NameError => e
  puts e.message
end
class Bld
  class << self
    def lit(s) = CodeLiteral.new(s)
    class CodeLiteral < String
      def inspect = to_s
    end
    class Lst < Array
      def two = self + self
    end
    def lst = Lst.new([1])
  end
end
p Bld.lit("abc").inspect, Bld.lit("abc").size
p Bld.lst.two
class A
  def self.klass_m = 1
end
class B
  def self.klass_m = 2
end
p A.method(:klass_m).owner, B.method(:klass_m).owner == A.method(:klass_m).owner, C2.method(:klass_m).owner == A.method(:klass_m).owner
p Object.instance_method(:respond_to?).owner
