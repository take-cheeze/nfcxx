# Methods named only by their def are found by a name the program builds at run time (no literal of a tested name here).
module Mix
  def mixed; 3; end
end

class Base
  def inherited; 1; end
end

class Leaf < Base
  include Mix
  def plain; 7; end

  def other; 9; end

  def self.klass_level; 8; end

  private

  def hidden; 2; end

  protected

  def guarded; 4; end
end

j = lambda { |a, b| [a, b].join }
leaf = Leaf.new
pl = j.call("pla", "in")
hid = "neddih".reverse
gu = "guar" + "ded"
inh = j.call("inher", "ited")
mix = j.call("mix", "ed")
none = j.call("no", "pe")
r = []
r << [leaf.respond_to?(pl), leaf.respond_to?(pl.to_sym), Leaf.method_defined?(pl), Leaf.method_defined?(pl.to_sym)]
r << [leaf.respond_to?(hid), leaf.respond_to?(hid, true), leaf.respond_to?(gu), leaf.respond_to?(gu, true)]
r << [Leaf.method_defined?(inh), Leaf.method_defined?(mix), leaf.respond_to?(inh), leaf.respond_to?(mix), Base.method_defined?(pl)]
r << [Leaf.method_defined?(none), leaf.respond_to?(none), leaf.respond_to?(none.to_sym), leaf.respond_to?(none, true)]
r << [Leaf.public_method_defined?(pl), Leaf.public_method_defined?(hid), Leaf.private_method_defined?(hid),
      Leaf.private_method_defined?(pl), Leaf.protected_method_defined?(gu), Leaf.protected_method_defined?(pl)]
r << [Leaf.instance_method(pl).bind(leaf).call, Leaf.instance_method(inh.to_sym).owner, Leaf.public_instance_method(pl).name,
      leaf.method(pl).call, leaf.method(mix.to_sym).call]
r << [Leaf.respond_to?(j.call("klass_", "level")), Leaf.method(j.call("klass_", "level")).call, leaf.respond_to?(j.call("klass_", "level"))]
r << [leaf.send(:respond_to?, "oth" + "er"), leaf.respond_to?(*["oth" + "er"]), (leaf.method(none) rescue $!.class)]
r
