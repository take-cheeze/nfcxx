class NmError < StandardError; end
class NmNoArg < StandardError
  def initialize = super()
end
class NmNilArg < StandardError
  def initialize = super(nil)
end
class NmText < StandardError
  def initialize = super("x")
end

def nm_seen
  yield
rescue StandardError => e
  [e.class, e.message, e.to_s, "#{e}"]
end

a = NmError.new
q = NmError.new("q")
r = [NmError.new == NmError.new("NmError"), NmError.new == NmError.new, NmError.new(nil) == NmError.new,
 NmError.new(nil) == NmError.new("NmError"), NmError.exception == NmError.new, NmError.exception == NmError.new("NmError"),
 a.message, a.to_s, "#{a}", NmError.new(nil).message, a.full_message.split(": ", 2)[1],
 nm_seen { raise NmError }, nm_seen { raise NmError, nil }, nm_seen { raise NmError.new }, nm_seen { raise a, nil },
 nm_seen { raise q, nil }, nm_seen { raise NmError, "m" }, nm_seen { raise NmNoArg }, nm_seen { raise NmNilArg },
 nm_seen { raise NmText }, NmNoArg.new.message, NmNilArg.new.message, NmText.new.message, NmNoArg.new == NmNoArg.new,
 NmNilArg.new == NmNilArg.new, NmText.new == NmText.new, a.exception.equal?(a), a.exception("new").message,
 a.exception("new") == a, a.exception(nil).equal?(a), a.exception(nil) == a, q.exception(nil).message,
 q.exception(nil) == a, q.message, a.dup == a, a.clone.message, nm_seen { raise ArgumentError },
 nm_seen { raise TypeError, "t" }, nm_seen { Integer("zz") }]
r
