# json's generator (the gem's generator.c, unmodified) under CRuby and lowered. The gem's Ruby part (lib/json/common.rb) is
# replaced by the constants and exceptions below, which the extension reads at Init.
module JSON
  class JSONError < StandardError; end
  class ParserError < JSONError; end
  class NestingError < ParserError; end
  class GeneratorError < JSONError; end
  NaN = Float::NAN
  Infinity = Float::INFINITY
  MinusInfinity = -Float::INFINITY
  Fragment = Struct.new(:json)
end

class Plain
  def to_s
    'plain'
  end
end

# the extension loads here, after the constants above (its Init reads them)
require 'generator'

# the gem's lib/json/ext/generator/state.rb (not loaded, see lib/): its initialize and configure, which replace the
# extension's initialize (it only warns that the Ruby part is missing)
module JSON
  module Ext
    module Generator
      class State
        def initialize(opts = nil)
          configure(opts) if opts && !opts.empty?
        end

        def configure(opts)
          _configure(opts)
        end
      end
    end
  end
end

def show(label)
  value = yield
  # a String's bytes are shown (inspect of a UTF-8 String differs between CRuby and the mruby-style inspect of the runtime)
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

G = JSON::Ext::Generator::State
doc = [1, -2, 2.5, nil, true, false, 'a"b\\c', { 'k' => [1, { 'n' => nil }] }, :sym]
show('plain') { G.new.generate(doc) }
show('pretty') { G.new(indent: '  ', space: ' ', object_nl: "\n", array_nl: "\n").generate(doc) }
show('class generate') { G.generate([1, 'x'], {}, nil) }
show('script safe') { G.new(script_safe: true).generate(["</a> "]) }
show('ascii only') { G.new(ascii_only: true).generate(['café']) }
show('nan denied') { G.new.generate([Float::NAN]) }
show('nan allowed') { G.new(allow_nan: true).generate([Float::INFINITY, -Float::INFINITY]) }
show('nesting') { G.new(max_nesting: 2).generate([[[1]]]) }
show('depth after') { s = G.new; s.generate([1]); s.depth }
show('fragment') { G.new.generate([JSON::Fragment.new('{"raw":1}')]) }
show('big int') { G.new.generate([2**70, -2**65]) }
show('fallback') { G.new.generate([Plain.new]) }
show('strict') { G.new(strict: true).generate([Plain.new]) }
