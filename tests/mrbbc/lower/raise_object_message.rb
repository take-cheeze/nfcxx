# raise object, message raises a copy of the exception object with the message (Exception#exception): the object keeps its own
# message, a rescue matches the class, the copy is another object, and raise object or raise Class, message are unchanged.
class Boom < StandardError; end
def caught
  yield
rescue => e
  [e.class, e.message]
end
o = Boom.new("orig")
copy = begin
  raise o, "new"
rescue Boom => e
  [e.equal?(o), e.message]
end
result = [copy, caught { raise o }, o.message, caught { raise Boom.new, "m2" }, caught { raise Boom, "m3" }]
result
