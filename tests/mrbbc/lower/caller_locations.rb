# caller and caller_locations in a method (CRuby's run): only properties that hold for CRuby's frames and the runtime's one
# stand-in frame (an Array of Strings, Locations whose path, label and lineno are a String, a String and an Integer)
def where
  c = caller
  l = caller_locations(1, 1)
  all = caller_locations
  [c.class, c.size >= 1, c.all? { |x| x.is_a?(String) }, l.size, l.first.path.class, l.first.lineno.class,
   l.first.label.class, l.first.base_label.class, l.first.absolute_path.class, all.size >= 1, caller(1, 0), caller_locations(0, 0),
   "#{l.first.path}:#{l.first.lineno}".include?(":")]
end
def outer = where
outer
