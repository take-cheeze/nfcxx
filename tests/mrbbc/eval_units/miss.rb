# a source no boot evaluated has no unit: the call raises NotImplementedError (CRuby would run it), the known one runs
class Widget
  class_eval "def known = :known"
end
puts Widget.new.known
src = ARGV.empty? ? "def known = :known" : "def other = 1"
begin
  Widget.class_eval(src)
  puts :evaluated
rescue NotImplementedError => e
  puts e.class
end
