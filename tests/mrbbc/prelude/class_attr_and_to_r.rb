# base.attr_accessor on a class that has a method_missing, String#to_r of any text, and super in initialize_copy
class Base
  class << self
    def method_missing(name, *args)
      name == :zap ? args : super
    end
    def respond_to_missing?(name, priv = false) = name == :zap
  end
end
class Kid < Base; end
module Defaults
  def attr_accessor(name, default: nil) = super(name)
end
class Conf
  extend Defaults
  attr_accessor :a, default: 1
end
module Post
  def self.prepended(base)
    base.attr_accessor :up, :down
    base.attr_reader :only
    base.attr_writer :set
  end
end
Kid.prepend Post
k = Kid.new
k.up = 3
k.set = 1
p k.up, k.down, k.only, Kid.zap(1)
Kid.class_eval { attr_accessor :late }
k.late = 5
p k.late
c = Conf.new
c.a = 2
p c.a
p "0.6.7".to_r, "1.5e2x".to_r, "-3/4a".to_r
p " 12_3.5 ".to_r, "abc".to_r, "".to_r, "1.".to_r, "3/ 4".to_r, "1__2".to_r, "+2/3/4".to_r, "1.2/3.4".to_r
p "1.2/3.4".to_r, "1/-3".to_r, "1/3.5e1".to_r, "1e40".to_r, "0x1f".to_r, "1._2".to_r, "1_".to_r, "_1".to_r, "1 /2".to_r, "1e".to_r, "-1.5/".to_r, "1e-3".to_r, "12345678901234567890.5".to_r
p(("1/0".to_r rescue $!.class))
class A < Hash; def initialize_copy(o) = p(super); end
A.new.dup
class B < Array; def initialize_copy(o) = p(super.equal?(self)); end
B[1].dup
class C; def initialize_copy(o) = p(super.equal?(self)); end
C.new.dup
