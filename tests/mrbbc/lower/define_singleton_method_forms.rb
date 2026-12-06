# define_singleton_method on a class (in its body, in a block of it and in a class method) and on an object
class Settings
  define_singleton_method(:version) { 3 }
  %w[alpha beta].each { |k| define_singleton_method("#{k}_enabled?") { k == "alpha" } }
  def self.setup(name, value)
    define_singleton_method(name) { value }
    define_singleton_method("#{name}?") { !!value }
  end
  def remember(v)
    define_singleton_method(:remembered) { [v, self.class] }
    self
  end
end
Settings.setup(:limit, 10)
o = Settings.new.remember(:x)
other = Settings.new
r = [Settings.version, Settings.__send__(:alpha_enabled?), Settings.__send__(:beta_enabled?), Settings.__send__(:limit)]
r << Settings.__send__(:limit?) << o.remembered << other.respond_to?(:remembered)
r << Object.new.define_singleton_method(:hi) { :hi }
r
