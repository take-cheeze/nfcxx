class NilMsgError < StandardError; end
class NilMsgOwnInit < StandardError
  def initialize(detail = nil) = super
end

def raised_nil
  raise NilMsgError, nil
rescue NilMsgError => e
  e.message
end

r = [NilMsgError.new(nil).message, NilMsgError.new.message, NilMsgError.new(nil).to_s, RuntimeError.new(nil).message,
 NilMsgOwnInit.new.message, NilMsgOwnInit.new(nil).message, NilMsgError.new("").message, NilMsgError.new("x").message,
 raised_nil]
r
