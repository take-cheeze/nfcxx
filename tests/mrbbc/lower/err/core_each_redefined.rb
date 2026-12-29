# CORE_EACH: `each` defined in Array itself. The pinned mruby's map, select, inject, include? and the rest of Array call it;
# the runtime's builtins iterate on their own, so the program is refused rather than run with another answer.
# (lower/core_each_subclass.rb is the each the program may have.)
$seen = []
class Array
  def each
    $seen.push(:own)
    self
  end
end
[1, 2].map { |x| x + 1 }
$seen
