# MIXIN_ONLY's other assumption: a define_method or an attr_* made through a block class_eval has no def of its own, so it
# keeps every self call dynamic (dm_id, dyn_reader), and the override is found.
class Base
  def shade = "base-shade"
  def tint = "base-tint"
  def run = [shade, tint]
end

class Defined < Base; end
Defined.class_eval { define_method(:shade) { "defined-shade" } }

class Read < Base
  def initialize = @tint = "read-tint"
end
Read.class_eval { attr_reader :tint }

[Base.new.run, Defined.new.run, Read.new.run]
