# LocalJumpError is a class of the runtime (a StandardError): a rescue of it, or of StandardError, takes the runtime's own
# raise of it (a yield with no block).
def m; yield; end
a = begin
  m
rescue => e
  [e.class, e.message]
end
b = begin
  m
rescue LocalJumpError => e
  [e.class, e.class.superclass, e.is_a?(StandardError)]
end
[a, b]
