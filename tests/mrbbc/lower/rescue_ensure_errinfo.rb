class MyErr < StandardError; end
class OtherErr < StandardError; end

def probe(mode, log)
  val = 10
  if mode == :ok
    val = 11
  elsif mode == :rescued
    val = 12
    raise MyErr, "caught"
  elsif mode == :unrescued
    val = 13
    raise OtherErr, "boom"
  elsif mode == :held_return
    return 99
  end
rescue MyErr
  log << "rescued"
ensure
  log << "ens:#{$!.nil? ? 'nil' : $!.class}"
  return val unless $!
end

log = []
out = [probe(:ok, log), probe(:rescued, log)]
begin
  probe(:unrescued, log)
rescue OtherErr => e
  out << e.message
end
out << probe(:held_return, log)
out << $!.nil?
out << log.join(",")
out
