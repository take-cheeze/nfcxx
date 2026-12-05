# a define_method body with a block parameter (&blk) is not lowered yet
class Wrap
  define_method(:run) { |a, &blk| blk.call(a) }
end
Wrap.new.run(1) { |x| x }
