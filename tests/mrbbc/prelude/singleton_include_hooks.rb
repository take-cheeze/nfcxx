# frozen_string_literal: false

# include in a `class << self` body: the module's included and append_features get the singleton class
module CB
  def self.included(b) = (b.extend(CMs); super)
  module CMs
    def define_callbacks(*n) = (p [:def, self, n])
  end
end
module AJ
  module Cbs
    include CB
    class << self
      include CB
      define_callbacks :execute
    end
  end
end

module Cn
  def self.extended(b) = b.instance_variable_set(:@_dependencies, [])
  def append_features(base)
    if base.instance_variable_defined?(:@_dependencies)
      base.instance_variable_get(:@_dependencies) << self
      false
    else
      return false if base < self
      @_dependencies.each { |d| base.include(d) }
      super
      base.extend const_get(:ClassMethods) if const_defined?(:ClassMethods)
      base.class_eval(&@_ib) if instance_variable_defined?(:@_ib)
    end
  end
  def included(base = nil, &b)
    if base.nil? then @_ib = b else super end
  end
end
module Cb2
  extend Cn
  included { @cbx = 1 }
  def run_cb(n) = [:run, n, self]
  module ClassMethods
    def define_callbacks(*n)
      p [:def, self, n]
      n.each { |x| define_method("_run_#{x}") { run_cb(x) } }
    end
  end
end
module Aj2
  module Cbs
    extend Cn
    include Cb2
    class << self
      include Cb2
      define_callbacks :execute
    end
    included { define_callbacks :perform }
  end
end
class Jb; include Aj2::Cbs; end
p Aj2::Cbs._run_execute, Jb.new._run_perform.first(2)
class Oq; end
s = Oq.singleton_class.singleton_class
p s, s.singleton_class?
Oq.singleton_class.define_singleton_method(:zz) { 4 }
p Oq.singleton_class.zz, s.method_defined?(:zz), s.method_defined?(:yy)
