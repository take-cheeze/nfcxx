# CORE_REDEF: --allow-core-redef (core_redef_allowed.flags) lowers a program that defines a core class's method again, which
# the closed world otherwise refuses, and the program's own methods are the ones that run: a def (Array#first), an alias to a
# core name (String#upcase) with the old one kept under another name, and an alias_method (Hash#key?).
class Array
  def first = "own first"
end
class String
  alias core_upcase upcase
  def upcase = "own " + core_upcase
end
class Hash
  def has(k) = "own " + k.to_s
  alias_method :key?, :has
end
[[1, 2].first, "a".upcase, {a: 1}.key?(:a)]
