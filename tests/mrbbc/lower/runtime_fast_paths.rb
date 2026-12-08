# The runtime's fast paths and caches (docs/notes/mrbbc-pathb-speed.md) give the answers of the general paths, before and
# after the state they cache changes.
r = []
# String#[start, length] of a long ASCII String: the ASCII check is cached until the String changes
s = "ab" * 100
r << s[150, 3] << s[199, 5]
s << "cd"
r << s[199, 3] << s.length
s.setbyte(0, 90)
r << s[0, 2]
# String#getbyte, negative and past the ends
r << s.getbyte(1) << s.getbyte(-1) << s.getbyte(202) << s.getbyte(-203)
# Array#<< through the general append, and a String's
a = []
a << 1 << [2]
t = +"x"
t << "y" << 122
r << a << t
# is_a? of a class (the superclass chain) and of a module
class Base; end
class Derived < Base; end
d = Derived.new
r << d.is_a?(Base) << d.is_a?(Derived) << Base.new.is_a?(Derived) << d.is_a?(Kernel)
r << 1.is_a?(Integer) << 1.is_a?(Numeric) << nil.is_a?(Object) << "a".is_a?(Array) << [].is_a?(Array) << {}.is_a?(Hash)
# a builtin called on core values at one site, then a program method of the name in the core class: the site sees it
def size_of(x) = x.size
r << size_of("abc") << size_of([1, 2])
class String
  def size = 42
end
r << size_of("abc") << size_of([1])
# a global read at one site, before and after it changes, and globals of the special names
$speed_g = 1
def read_g = $speed_g
r << read_g
$speed_g = 2
r << read_g << $stdout.nil? << $0.nil?
r
