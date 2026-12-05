# a define_method body with keyword parameters takes the call's keywords; a body without them takes the hash as an argument
class Conf
  define_method(:conf) { |a, b: 1, **rest| [a, b, rest] }
  define_method(:wrap) { |*args, **kwargs| [args, kwargs] }
  define_method(:plain) { |h| h }
  def self.forward(name)
    define_method("#{name}_fwd") { |*args, **kwargs| __send__(name, *args, **kwargs) }
  end
end
Conf.forward(:conf)
c = Conf.new
r = [c.conf(1), c.conf(1, b: 2), c.conf(1, b: 2, z: 3), c.wrap(1, 2, k: 3), c.wrap, c.plain(x: 1), c.__send__(:conf_fwd, 5, b: 6)]
r
