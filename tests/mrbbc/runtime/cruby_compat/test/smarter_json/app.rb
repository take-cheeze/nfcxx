# smarter_json's C extension (unmodified; not its Ruby part), under CRuby and lowered
# Init reads the error classes the gem's Ruby part defines: stand-ins
module SmarterJSON
  class Error < StandardError; end
  class ParseError < Error; end
  class EncodingError < Error; end
  Warning = Struct.new(:message)
end
require 'smarter_json'
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}"
end
show('object') { SmarterJSON.parse_c('{"a": [1, 2.5, "x", true, null]}', {}) }
show('lenient') { SmarterJSON.parse_c("{a: 1, /* c */ b: 'two',}", {}) }
show('bad') { SmarterJSON.parse_c('{"a": ', {}) }
