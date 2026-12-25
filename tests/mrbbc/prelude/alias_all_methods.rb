# alias_method of every public Object method (OpenStruct), and of the private raise and block_given?
class Rec
  def initialize = @a = 1
  instance_methods.each do |m|
    next if m.match(/\W$/)
    alias_method "#{m}!", m
  end
  alias_method :raise!, :raise
  private :raise!
  alias_method :block_given!, :block_given?
  private :block_given!
  def fail_it = raise!(ArgumentError, "x")
  def given = block_given!
end
r = Rec.new
p r.class!, r.respond_to?(:display!), r.instance_variable_get!(:@a), r.frozen?, r.then! { 5 }, r.is_a!(Rec) rescue p $!.class
r.tap! { |x| p x.equal?(r) }
begin
  r.fail_it
rescue ArgumentError => e
  p e.message
end
p r.given { }, r.given
"abc".display
puts
12.display
puts
p r.instance_variables!, r.object_id! == r.object_id, r.dup!.class
