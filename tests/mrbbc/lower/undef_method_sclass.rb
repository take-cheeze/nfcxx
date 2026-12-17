# OP_UNDEF, __method__, and private :sym / include in class << self

module HelperMod
  def mod_helper
    :from_mod
  end
end

class Demo
  def greet
    [__method__, [1].map { __method__ }.first]
  end

  def to_remove
    :ok
  end
  undef to_remove

  class << self
    include HelperMod

    def pub_cls
      :pub
    end

    def priv_cls
      :priv
    end
    private :priv_cls

    def call_priv
      priv_cls
    end

    def cls_to_remove
      :gone
    end
    undef cls_to_remove
  end
end

d = Demo.new
undef_inst = begin
  d.to_remove
rescue NoMethodError
  :no_inst
end

undef_cls = begin
  Demo.cls_to_remove
rescue NoMethodError
  :no_cls
end

priv_err = begin
  Demo.priv_cls
rescue NoMethodError
  :priv_err
end

[__method__, d.greet, undef_inst, Demo.mod_helper, Demo.pub_cls, Demo.call_priv, priv_err, undef_cls]
