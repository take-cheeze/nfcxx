# obj.singleton_class.prepend of a class (mrbbc_prepend_singleton): CRuby's TypeError (the pinned mruby has no singleton_class).
class P; end
class Q; end
o = P.new
o.singleton_class.prepend(Q)
nil
