p Regexp.respond_to?(:timeout=), Regexp.timeout
Regexp.timeout ||= 1
p Regexp.timeout
Regexp.timeout = nil
begin
  Regexp.timeout = -1
rescue ArgumentError => e
  p e.message
end
p Regexp.timeout, Regexp.new("a").source
class Other
  attr_accessor :timeout
end
p Other.new.timeout
