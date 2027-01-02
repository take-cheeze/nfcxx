# CORE_RESULTS: programs that break a line's assumption: a method of the name in a class of the program's, a module
# prepended to Integer, and method_missing. The lines must not be taken there (and the checks of --check-core-results,
# which hold for the builtins only, must not fire).
class B
  def include?(a) = "own"
  def &(o) = "amp"
  def size = :x
  def split(a) = 5
  def gsub(a, b) = nil
end
module M
  def abs = "prepended"
end
Integer.prepend(M)
class Any
  def method_missing(n, *a) = "mm"
  def respond_to_missing?(n, p = false) = true
end
def run(x, y)
  [x.include?(1), x & 1, x.size, x.split("a"), x.gsub("a", "b"), y.abs, y & 3, y << 2, y.nil?]
end
def any(x) = [x.keys, x.chars, x.empty?, x.ord, x.nil?]
[run(B.new, -3), run(B.new, 4), any(Any.new), [1, 2].include?(1), "ab".split("a"), 5.respond_to?(:abs), Any.new.respond_to?(:zzz)]
