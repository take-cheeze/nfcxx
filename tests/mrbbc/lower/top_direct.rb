# TOP_DIRECT: a top-level def that is the name's only definition, and no builtin's name, is called directly from methods
# and their blocks. CALL_INLINE then lowers a small one in place, with its is_a? of a core class and its returns of nil,
# true, false and self.
def head_of(x)
  return nil unless x.is_a?(Array)
  h = x[0]
  h.is_a?(String) ? h : nil
end
def textual(x)
  return true if x.is_a?(String)
  false
end
def itself_or(x) = x.is_a?(Hash) ? x : self
def twice_plus(a, b) = a * 2 + b
def describe(x)
  h = head_of(x)
  [h, textual(x), textual(h), twice_plus(x.is_a?(Array) ? x.size : 0, 1)]
end
def each_described(list)
  out = []
  list.each { |x| out << describe(x) }
  out
end
class Walker
  def initialize(items) = @items = items
  def heads = @items.map { |x| head_of(x) }
  def count = @items.count { |x| textual(x) }
end
module Tools
  def self.heads(list) = list.map { |x| head_of(x) }
end
class Words < Array; end
w = Words.new
w << "sub" << 1
items = [["let", 1], [1, "let"], "str", nil, 3, { a: 1 }, [], w, [:sym]]
[each_described(items), Walker.new(items).heads, Walker.new(items).count, Tools.heads(items), itself_or({ k: 1 }).keys,
 itself_or(1).equal?(self), head_of(["a"]), textual(:a)]
