# Method and UnboundMethod of the builtin methods of the core classes: arity and parameters are CRuby's.
r = []
um = Integer.public_instance_method(:to_f)
r << um.class << um.parameters << um.arity << um.owner
r << Integer.instance_method(:+).parameters << Integer.instance_method(:+).arity
r << Integer.public_instance_method(:to_s).arity << Integer.public_instance_method(:to_s).parameters
r << Integer.public_instance_method(:between?).owner
r << Float.public_instance_method(:to_i).arity
r << String.public_instance_method(:upcase).parameters
r << String.public_instance_method(:sub).arity
r << Array.public_instance_method(:first).parameters << Array.public_instance_method(:push).parameters
r << Array.public_instance_method(:size).arity
r << Hash.public_instance_method(:fetch).arity << Hash.public_instance_method(:key?).parameters
r << Array.public_instance_method(:map).owner
r << Integer.public_instance_method(:nil?).owner
m = 3.method(:to_f)
r << m.class << m.arity << m.parameters << m.owner
r << "s".method(:size).arity
r << [1].method(:push).parameters
# the delegation of activesupport/delegation.rb: the definition text follows the parameters
[:to_f, :to_s, :+, :abs].each do |name|
  ps = Integer.public_instance_method(name).parameters
  r << (ps.map(&:first).intersect?([:opt, :rest, :keyreq, :key, :keyrest]) ? "..." : ps.filter_map { |t, a| a if t == :req }.push("&").join(", "))
end
# a name no class of the chain owns is a NameError, as CRuby's
begin
  Integer.public_instance_method(:no_such_method)
rescue NameError => e
  r << e.class
end
# unbind and bind of a builtin method
b = Integer.public_instance_method(:to_f).bind(5)
r << b.arity << b.owner
r << Integer.public_instance_method(:to_f).bind(5).unbind.class
begin
  Integer.public_instance_method(:to_f).bind("s")
rescue TypeError => e
  r << e.class
end
r
