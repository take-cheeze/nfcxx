# frozen_string_literal: true

# super of a module's method on a class that extends several modules defining it, called in an included block (ActiveRecord::Base)
module Conc
  def self.extended(base) = base.instance_variable_set(:@deps, [])
  def append_features(base)
    if base.instance_variable_defined?(:@deps)
      base.instance_variable_get(:@deps) << self
      false
    else
      return false if base < self
      @deps.each { |d| base.include(d) }
      super
      base.extend const_get(:ClassMethods) if const_defined?(:ClassMethods)
      base.class_eval(&@blk) if instance_variable_defined?(:@blk)
    end
  end
  def included(base = nil, &block)
    if base.nil?
      @blk = block
    else
      super
    end
  end
end
class GenMethods < Module; end
module Core
  extend Conc
  module ClassMethods
    def init_generated = generated_assoc
    def generated_assoc
      @assoc ||= begin
        mod = const_set(:GeneratedAssoc, Module.new)
        private_constant :GeneratedAssoc
        include mod
        mod
      end
    end
  end
end
module Scoping
  extend Conc
  module ClassMethods
    def other = 1
  end
end
module AM
  extend Conc
  module ClassMethods
    def am = 1
  end
end
module Attrs
  extend Conc
  include AM
  included do
    init_generated
    include Scoping
  end
  module ClassMethods
    def init_generated
      @gen = const_set(:Gen, GenMethods.new)
      private_constant :Gen
      include @gen
      super
    end
  end
end
class Base
  include Core
  include Attrs
end
p Base.singleton_class.include?(Core::ClassMethods), Base.other, Base.am
class User < Base
  init_generated
end
p User.ancestors.size, Base.ancestors.size
