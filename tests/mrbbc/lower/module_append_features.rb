$log = []
module Conc
  def self.extended(base)
    base.instance_variable_set(:@deps, [])
  end

  def append_features(base)
    $log << [:af, base.to_s]
    if base.instance_variable_defined?(:@deps)
      false
    else
      return false if base < self
      super
      base.extend const_get(:ClassMethods) if const_defined?(:ClassMethods)
      base.class_eval(&@blk) if instance_variable_defined?(:@blk)
    end
  end

  def included(base = nil, &block)
    if base.nil?
      @blk = block
    else
      $log << [:inc, base.to_s]
      super
    end
  end
end
module AE
  extend Conc
  included do
    @registry = :set
  end
  module ClassMethods
    def action(n); n; end
  end
end
class Base; end
class Sub < Base
  include AE
end
class Plain
  include AE
end
[$log, Sub.respond_to?(:action), Plain.respond_to?(:action), Sub.instance_variable_get(:@registry), Plain.include?(AE), Sub.include?(AE)]
