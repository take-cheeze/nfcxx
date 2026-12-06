# obj.singleton_class as the receiver of remove_method (its value not read), class_eval of a block that only defines
# methods, and define_method (also through send): obj's singleton methods (CRuby's run: the pinned mruby has no
# singleton_class).
class Svc
  def later = :plain

  def capture
    define_singleton_method(:later) { :captured }
    yield later
  ensure
    singleton_class.remove_method(:later)
  end
end

module Engine
  def self.setup(object)
    object.singleton_class.class_eval do
      def hooked(x) = [self, x]
    end
  end
end

class Host; end
Engine.setup(Host)
s = Svc.new
inner = s.capture { |v| v }
after = s.later
again = s.capture { |v| v }
err = begin
  s.singleton_class.remove_method(:later)
rescue NameError => e
  e.class
end
o = Object.new
o.singleton_class.send(:define_method, :twice) { |v| v * 2 }
o.singleton_class.define_method(:thrice) { |v| v * 3 }
o.singleton_class.class_eval do
  def four = 4
end
Host.singleton_class.define_method(:kind) { :host }
[inner, after, again, err, Host.hooked(1), o.twice(4), o.thrice(2), o.four, Host.kind, Object.new.respond_to?(:twice)]
