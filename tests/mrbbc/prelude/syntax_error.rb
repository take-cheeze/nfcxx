# SyntaxError, which nothing raises in a closed program
p SyntaxError.superclass, SyntaxError.new("bad").message
begin
  raise SyntaxError, "worse"
rescue ScriptError => e
  p e.class
end
