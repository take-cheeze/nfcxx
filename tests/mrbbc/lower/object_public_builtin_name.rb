# a public method of Object with the name of a builtin: a core value that has the builtin keeps it, another answers the method
class Object
  def size
    77
  end
  def first
    78
  end
end
[[1].size, "ab".size, 5.5.size, nil.size, [1].first, 5.first, :a.first, [5.5, [1, 2]].map(&:size)]
