# CORE_REDEF: alias_method of two literal names, the new one a core method of the reopened class (Hash#key?).
class Hash
  def has(k) = k
  alias_method :key?, :has
end
{ a: 1 }.key?(:a)
