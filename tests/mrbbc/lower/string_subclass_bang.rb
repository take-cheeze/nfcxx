# a String subclass that redefines String methods (as ActiveSupport::SafeBuffer does): a plain String still has the builtins
class Buffer < String
  def sub!(*args) = [:sub!, args.size]
  def gsub!(*args) = [:gsub!, args.size]
  def tr(*args) = [:tr, args.size]
  def tr!(*args) = [:tr!, args.size]
  def tr_s(*args) = [:tr_s, args.size]
  def tr_s!(*args) = [:tr_s!, args.size]
  def slice!(*args) = [:slice!, args.size]
  def reverse! = [:reverse!, 0]
end
def text = +"hello"
def all(s) = [s.sub!(/l/, "L"), s.gsub!("l", "r"), s.tr("h", "j"), s.tr!("e", "a"), s.tr_s("L", "l"), s.tr_s!("o", "u"), s.slice!(0), s.reverse!]
kept = text
r = [all(kept), kept, all(Buffer.new("hello"))]
begin
  all(:hello)
rescue NoMethodError => e
  r << e.class
end
r
