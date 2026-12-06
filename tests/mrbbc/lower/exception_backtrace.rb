# Exception#backtrace (an Array of Strings for a raised exception; the runtime's one entry is the program's name) and
# Exception#exception: itself without an argument or with itself, else a clone with the new message
def boom
  raise ArgumentError, "bad"
end
r = []
begin
  boom
rescue => e
  bt = e.backtrace
  r << bt.class << (bt.size >= 1) << bt.all? { |l| l.is_a?(String) } << bt.first.class
  r << e.exception.equal?(e) << e.exception(e).equal?(e)
  f = e.exception("worse")
  r << f.class << f.message << e.message << f.equal?(e) << f.backtrace.class
  begin
    raise f
  rescue ArgumentError => g
    r << g.message << g.equal?(f)
  end
end
r
