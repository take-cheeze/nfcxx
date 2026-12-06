# `def obj.m` in a method or a block defines a singleton method of obj, wherever it runs (lib/migration/safe_migrate.rb's
# `def e.cause` on an error)
class Wrapper
  def decorate(o, tag)
    def o.tag = :tagged
    [1].each { def o.more = :more }
    o
  end
end
a = Wrapper.new.decorate(Object.new, :x)
b = Object.new
[a.tag, a.more, b.respond_to?(:tag)]
