# ARY_OPERAND's assumption broken by define_method and alias: key? and has_key? are the program's.
class Hash
  define_method(:key?) { |k| [:dm, k] }
  def look(k) = [:look, k]
  alias has_key? look
end
def k(h, a) = [h.key?([a, 2]), h.has_key?([a, 2])]
r = [k({[1, 2] => 3}, 1), k({}, 4)]
r
