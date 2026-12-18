# super from a program's own included, extended, inherited and method_added reaches CRuby's default hook (a no-op)
module Cn
  def included(base = nil, &block)
    if base.nil?
      @blk = block
    else
      (@log ||= []) << [:included, base.name]
      super
    end
  end

  def extended(base)
    (@log ||= []) << [:extended, base.name]
    super
  end

  def log = @log
end
module M
  extend Cn
end
class Base
  def self.inherited(sub)
    (@subs ||= []) << sub.name
    super
  end

  def self.method_added(name)
    (@added ||= []) << name
    super
  end
end
# the hooks themselves (calling them by hand: they reach CRuby's no-op defaults through super)
Base.inherited(Base)
Base.method_added(:foo)
class A; include M; end
class C; end
C.extend(M)
[M.log, Base.instance_variable_get(:@subs), Base.instance_variable_get(:@added)]
