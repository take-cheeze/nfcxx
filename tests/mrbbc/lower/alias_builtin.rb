class Object
  def blank?
    respond_to?(:empty?) ? !!empty? : nil?
  end
end
class Array
  alias_method :blank?, :empty?
  alias_method :len, :size
end
class Hash
  alias_method :blank?, :empty?
end
class String
  alias text to_s
  alias has? include?
end
class Foo
  def to_s; "foo"; end
end
r = []
r << [[].blank?, [1].blank?, {}.blank?, {a: 1}.blank?, nil.blank?, "".blank?]
r << [[1, 2].len, "ab".text, "abc".has?("b"), "abc".has?("z")]
r << [1].send(:blank?)
r << [].method(:blank?).call
r << [].respond_to?(:blank?)
r << "x".send(:has?, "x")
r
