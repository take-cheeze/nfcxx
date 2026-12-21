# Under --strip-symtab there is no table of names to read: the name of a Symbol is looked up in the def rows by its text.
# `private :name` after the def, respond_to? and method_defined? of a Ruby-defined method must still find it.
class Chip
  def initialize(t); @t = t; end
  def flags(i)
    return nil if @t.nil? || i.nil? || i == 0
    @t.getbyte(i)
  end
  private :flags
  def starred(i)
    f = flags(i)
    f && f > 1
  end
  def shown; 7; end
  public :shown
end
c = Chip.new("\x01\x02\x03")
priv = begin; c.flags(1); rescue NoMethodError; :private; end
[c.starred(2), priv, c.shown, c.respond_to?(:starred), Chip.method_defined?(:starred)]
