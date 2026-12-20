# raise Class, message, backtrace, cause: e (error_reporter.rb's unexpected): the cause is recorded, the backtrace argument is
# accepted; raise Obj, cause: nil clears the cause.
class Boom < StandardError; end
def go(e)
  raise Boom, "wrapped: #{e.message}", ["a:1", "b:2"], cause: e
end
def go2(e)
  raise Boom.new("obj"), cause: nil
end
log = []
begin
  begin
    raise ArgumentError, "inner"
  rescue => e
    go(e)
  end
rescue Boom => b
  log << [b.message, b.cause.class.to_s, b.cause.message]
end
begin
  begin
    raise ArgumentError, "inner2"
  rescue => e
    go2(e)
  end
rescue Boom => b
  log << [b.message, b.cause.nil?]
end
log
