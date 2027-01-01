# The self of a method the program adds to Object or to another core class is any value of it, nil and the numbers
# among them, not an instance of a class of the program: `nil?`, `is_a?` and `class` of it are asked of the value.
class Object
  def blank?
    respond_to?(:empty?) ? !!empty? : nil?
  end

  def strq = is_a?(String)
end
class NilClass
  def nq = [nil?, is_a?(NilClass), is_a?(Object), self.class]
end
class Integer
  def iq = [nil?, is_a?(Integer), is_a?(Comparable)]
end
class Pt
  def pq = [nil?, is_a?(Pt), is_a?(String), blank?, strq]
end
r = []
r << [[].blank?, [1].blank?, nil.blank?, "".blank?, 3.blank?, Pt.new.blank?]
r << [nil.strq, "s".strq, 1.strq, :a.strq]
r << nil.nq << 5.iq << Pt.new.pq
r
