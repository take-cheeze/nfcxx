# Class method sends go through the method cache (find_sdef_chain): one call site, called again after the class
# redefines the method, a subclass defines its own, the class extends a module and the subclass's method is removed. The
# .want is CRuby's run (the pinned mruby has no singleton_class).
module Ext
  def tag = :ext
  def only_ext = :e
end

class Base
  def self.tag = :base1
end

class Kid < Base
end

def call_tag(c) = c.tag

def call_ext(c)
  c.only_ext
rescue NoMethodError
  :none
end

r = [call_tag(Base), call_tag(Kid), call_ext(Base), call_ext(Kid)]
class Base
  def self.tag = :base2
end
r << call_tag(Base) << call_tag(Kid)
class Kid
  def self.tag = :kid
end
r << call_tag(Base) << call_tag(Kid)
Base.extend(Ext)
r << call_tag(Base) << call_ext(Base) << call_ext(Kid)
Kid.singleton_class.remove_method(:tag)
r << call_tag(Kid)
r
