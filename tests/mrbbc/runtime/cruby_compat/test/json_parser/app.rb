# json's parser (the gem's parser.c, unmodified) under CRuby and lowered. The gem's Ruby part (lib/json/common.rb) is replaced by
# the constants and exceptions below, which the extension reads at Init; the parser's Ruby-level JSON.parse is not used.
module JSON
  class JSONError < StandardError; end
  class ParserError < JSONError; end
  class NestingError < ParserError; end
  class GeneratorError < JSONError; end
  NaN = Float::NAN
  Infinity = Float::INFINITY
  MinusInfinity = -Float::INFINITY
end

# the extension loads here, after the constants above (its Init reads them)
require 'parser'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

P = JSON::Ext::Parser
show('null') { P.parse('null', {}) }
show('ints') { P.parse('[1, -2, 3000000000000000000000]', {}) }
show('floats') { P.parse('{"a": 1.5e3, "b": -0.25}', {}) }
show('string') { P.parse('"tab\tq\"x\\u0041"', {}).bytes }
show('nested') { P.parse('{"a":[true,false,null,{"b":[]}]}', {}) }
show('symbolize') { P.parse('{"k":1}', { symbolize_names: true }) }
show('error') { P.parse('[1,', {}) }
show('trailing') { P.parse('[1] x', {}) }
show('nan allowed') { P.parse('[NaN, Infinity]', { allow_nan: true }) }
show('nan denied') { P.parse('[NaN]', {}) }
show('depth') { P.parse('[[[1]]]', { max_nesting: 2 }) }
show('freeze') { P.parse('["a"]', { freeze: true }).first.frozen? }
show('big float') { P.parse('[1e400, 0.1]', {}) }
show('surrogates') { P.parse('"😀"', {}).bytesize }
show('empty') { P.parse('  ', {}) }
