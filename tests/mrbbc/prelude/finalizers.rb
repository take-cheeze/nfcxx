# frozen_string_literal: true

# ObjectSpace.define_finalizer (concurrent-ruby's locals): run at the end of the program, after its at_exit blocks
class Res
  def self.closer(name) = proc { |id| puts "closed #{name} #{id.class}" }
end
KEEP = [Res.new, Res.new]
p ObjectSpace.define_finalizer(KEEP[0], Res.closer("a")).size
ObjectSpace.define_finalizer(KEEP[1], Res.closer("b"))
p ObjectSpace.undefine_finalizer(KEEP[1]).equal?(KEEP[1])
begin
  ObjectSpace.define_finalizer(KEEP[0], 3)
rescue ArgumentError => e
  p e.message
end
begin
  ObjectSpace.define_finalizer(:sym, Res.closer("c"))
rescue ArgumentError => e
  p e.message
end
begin
  ObjectSpace.define_finalizer("lit", Res.closer("c"))
rescue FrozenError => e
  p e.message
end
at_exit { puts "at_exit" }
