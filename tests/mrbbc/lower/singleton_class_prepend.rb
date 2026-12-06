# obj.singleton_class.prepend(M) (mrbbc_prepend_singleton; CRuby's run, the pinned mruby has no singleton_class): M's methods go
# before obj's own singleton methods, the modules it extends and its class, and super in them goes on in that order; a later
# prepend comes first, several in one call keep their order, and extend after (or before) a prepend still works. Discourse's
# `e.singleton_class.prepend(FilteredBacktrace)` on a rescued exception.
# (super is read into a local first: the codegen of `"x" + super + "y"` reads a register it never set)
module Loud
  def hi
    s = super
    "LOUD(" + s + ")"
  end
end
module Tag
  def hi
    s = super
    "tag[" + s + "]"
  end
end
module Extra
  def bye = "bye"
  def hi
    s = super
    "extra " + s
  end
end
module Tail
  def tail = "tail"
end
class P
  def hi = "hi"
end
module Filtered
  def message
    s = super
    "filtered: " + s
  end
end
class Failure < StandardError; end

out = []
o = P.new
o.singleton_class.prepend(Loud)
out << o.hi << P.new.hi
q = P.new
q.extend(Extra)
q.singleton_class.prepend(Loud)
out << q.hi << q.bye
r = P.new
def r.hi
  s = super
  "own " + s
end
r.singleton_class.prepend(Tag, Loud)
out << r.hi
r.singleton_class.prepend(Loud)
r.extend(Tail)
out << r.hi << r.tail
s = P.new
s.singleton_class.prepend(Tag)
s.singleton_class.prepend(Loud)
out << s.hi
def self_prepend(obj)
  obj.instance_eval do
    singleton_class.prepend(Tag)
    nil
  end
  obj.hi
end
out << self_prepend(P.new)
begin
  raise Failure, "boom"
rescue Failure => e
  e.singleton_class.prepend(Filtered)
  out << e.message
end
out
