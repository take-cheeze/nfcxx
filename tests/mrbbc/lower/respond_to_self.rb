# respond_to?(name) and respond_to?(name, include_all) as self calls (Discourse's acl/permissions.rb,
# cooked_processor_mixin.rb, html_to_markdown.rb): a private method answers only with include_all, as CRuby's; and the
# same on a receiver. Kernel#hash of self (Discourse's sidekiq_logster_reporter.rb): the hash eql? and Hash keys use.
class Visitor
  def visit(name)
    visitor = "visit_#{name}"
    respond_to?(visitor, true) ? send(visitor) : :none
  end

  def checks
    [respond_to?(:visit), respond_to?(:helper), respond_to?(:helper, true), respond_to?("helper", false),
     respond_to?(:missing, true), respond_to?(:visit_b, nil)]
  end

  def visit_a = :a

  def same_hash?(other) = hash == other.hash

  def hash_eq_obj = hash == self.hash

  def in_hash?(h) = h.key?(self) && h[self] == hash

  private

  def visit_b = :b

  def helper = 1
end

v = Visitor.new
w = Visitor.new
r = [v.visit("a"), v.visit("b"), v.visit("c"), v.checks]
r << [v.respond_to?(:helper), v.respond_to?(:helper, true), v.respond_to?(:visit_a)]
r << [v.hash_eq_obj, v.same_hash?(w), v.same_hash?(v), v.hash.is_a?(Integer)]
h = {v => v.hash}
r << [v.in_hash?(h), w.in_hash?(h)]
def top_helper = 1
r << [respond_to?(:top_helper), respond_to?(:top_helper, true)]
r
