# Methods whose names appear only as a def (no Symbol literal, no call) are listed by their names.
# Sorted: CRuby lists them in its method table's order, not in definition order.
module Mix
  def mixed; end
end

class Base
  def base_one; end

  def base_two; end
end

class Leaf < Base
  include Mix
  def alpha; end

  def beta; end

  def gamma; end

  attr_accessor :delta

  private

  def hidden; end

  def hidden_too; end
end

leaf = Leaf.new
own = Leaf.instance_methods(false)
r = [own.sort, own.size, Leaf.public_instance_methods(false).sort, Leaf.private_instance_methods(false).sort,
     Leaf.instance_methods.map { |m| m.to_s }.select { |n| n.start_with?("al", "be", "ga", "delt", "base_", "mix") }.sort, Base.instance_methods(false).sort, Mix.instance_methods.sort,
     own.map { |m| m.to_s }.sort, own.include?("al".+("pha").to_sym), Leaf.method_defined?("ga".+("mma")),
     leaf.respond_to?("be".+("ta")), own.map { |m| leaf.respond_to?(m) }.uniq]
r
