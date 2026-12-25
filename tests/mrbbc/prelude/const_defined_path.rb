# const_defined? of a path, const_source_location, method_defined? of a name only other classes have
module A; module B; class C; X = 1; end; end; end
p Object.const_defined?("A::B::C"), Object.const_defined?("A::B::D"), A.const_defined?("B::C::X"), Object.const_defined?("A::Nope::C")
p Object.const_defined?("::A::B"), Object.const_defined?(:A)
n = "ActiveRecord::Foo"; p Object.const_defined?(n)
begin; Object.const_defined?("a::B"); rescue NameError => e; p e.message; end
begin; Object.const_defined?("A::b"); rescue NameError => e; p e.message; end
begin; Object.const_defined?("A::B::C::X::Y"); rescue TypeError => e; p e.message; end
begin; p Object.const_defined?(""); rescue NameError => e; p e.message; end
p A.const_defined?("String"), A.const_defined?("String", false), A.const_defined?("B::String")
class A2; X = 1; end
p A2.const_source_location(:X).nil?, A2.const_source_location(:Nope), Object.const_source_location("A2").nil?
class Base; def initialize = @b = { a: 1 }
  def each_pair; @b.each_pair { |k, v| yield k, v }; self; end; end
class M < Base
  def each_pair
    return enum_for :each_pair unless block_given?
    super
  end
  alias_method :each, :each_pair unless method_defined?(:each)
  alias_method :find, :each_pair unless method_defined?(:find)
end
M.new.each { |k, v| p [k, v] }
M.new.each { |k| p k }
p M.method_defined?(:each), M.new.respond_to?(:each)
class M3; end
p %i[each map size find to_a tap then dup freeze zork instance_variable_get puts display extend nil? itself length key? name call].map { |n| [n, M3.method_defined?(n), M3.private_method_defined?(n)] }
