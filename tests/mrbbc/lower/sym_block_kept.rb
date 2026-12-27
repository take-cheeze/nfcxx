# A Symbol block keeps the builtin it found for a core class: other receivers, other names and a later def are looked up again
class Row < Array
  def first = :row
end
rows = [[1, 2], [3, 4]]
out = [rows.map(&:first), [[5], Row.new([6]), [7]].map(&:first), rows.map(&:last), [[1], { 2 => 3 }, [4]].map(&:size),
       ["ab", [1], "c"].map(&:size), rows.map(&:first)]
class Array
  def first = :redefined
end
out << rows.map(&:first) << rows.sort_by(&:last) << [3, 1].map(&:to_s)
out
