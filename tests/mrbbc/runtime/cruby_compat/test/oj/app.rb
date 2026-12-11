# oj's C extension (the gem's ext/oj, unmodified) under CRuby and lowered. The gem's Ruby part is not loaded: the constants
# and classes below stand for what its Init reads (lib/ holds empty files for the features it requires).
class BigDecimal; end
class Date; end
class DateTime < Date; end
class StringIO; end
class Rational; end
# Init reads Enumerable by name; the runtime loads Enumerable from the program's own module definition
module Enumerable; end

module Oj
  class Error < StandardError; end
  class ParseError < Error; end
  module Bag; end
end

require 'oj'

def show(label)
  value = yield
  # a String's bytes are shown (inspect of a UTF-8 String differs between CRuby and the mruby-style inspect of the runtime)
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

show('load') { Oj.load('{"a":[1,2.5,null,true,"x"]}') }
show('load symbols') { Oj.load('{"a":1}', symbol_keys: true) }
show('load nested') { Oj.load('[[[], {}], {"b": {"c": [1e3, -0.5]}}]') }
show('load big') { Oj.load('[123456789012345678901234567890]') }
show('load escapes') { Oj.load('"tab\tq\"x\\u0041"') }
# the message's [file:line] (oj's own, cut at its buffer's end for a long path) is not compared: the first part is
show('load error') do
  Oj.load('[1,')
rescue Oj::ParseError => e
  "ParseError: #{e.message.split(' [').first}"
end
show('dump compat') { Oj.dump({ 'a' => [1, 2.5, nil, true, 'x"y'] }, mode: :compat) }
show('dump strict') { Oj.dump([1, 'two', nil, false], mode: :strict) }
show('dump floats') { Oj.dump([1.5e300, 0.1, -0.0], mode: :compat) }
show('dump escapes') { Oj.dump("tab\t\u0001 \"q\"", mode: :compat) }
show('dump indent') { Oj.dump({ 'k' => [1, 2] }, mode: :compat, indent: 2) }
show('dump nan strict') { Oj.dump([Float::NAN], mode: :strict) }
show('dump big') { Oj.dump([2**70, -2**65], mode: :compat) }
