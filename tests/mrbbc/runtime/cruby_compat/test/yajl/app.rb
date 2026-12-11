# yajl-ruby's C extension (yajl/yajl, the gem's ext/yajl, unmodified) under CRuby and lowered. The gem's Ruby part (lib/yajl.rb's
# Parser.parse and Encoder.encode helpers) is not used: the program calls the extension's classes directly.
require 'yajl'

def show(label)
  value = yield
  # a String's bytes are shown (inspect of a UTF-8 String differs between CRuby and the mruby-style inspect of the runtime)
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

show('scalars') { Yajl::Parser.new.parse('[null, true, false, 12, -3.5, "x"]') }
show('nested') { Yajl::Parser.new.parse('{"a":{"b":[1,2,{"c":"d"}]}}') }
show('big') { Yajl::Parser.new.parse('[123456789012345678901234567890, 1e400]') }
show('escapes') { Yajl::Parser.new.parse('"tab\tq\"x\\u0041\\n"') }
show('utf8') { Yajl::Parser.new.parse('"café"').bytesize }
show('comments') { Yajl::Parser.new(allow_comments: true).parse('[1, /* c */ 2]') }
show('comments denied') { Yajl::Parser.new.parse('[1, /* c */ 2]') }
show('error') { Yajl::Parser.new.parse('[1,') }
show('trailing') { Yajl::Parser.new.parse('[1] 2') }
show('encode') { Yajl::Encoder.new.encode({ 'a' => [1, 2.5, nil, true, 'x"y'] }) }
show('pretty') { Yajl::Encoder.new(pretty: true, indent: '  ').encode({ 'k' => [1, 2] }) }
show('symbols') { Yajl::Encoder.new.encode({ a: :b }) }
show('big encode') { Yajl::Encoder.new.encode([2**70, -2**65]) }
show('nested encode') { Yajl::Encoder.new.encode([[[]], {}, ['']]) }
