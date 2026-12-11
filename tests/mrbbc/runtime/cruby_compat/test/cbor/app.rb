# cbor's C extension (the gem's ext/cbor, unmodified) under CRuby and lowered. The gem's Ruby entry point (lib/cbor.rb) is not
# loaded: the program requires the extension by its feature, and the module functions are the extension's.
require 'cbor'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

show('ints') { CBOR.dump([0, 1, 23, 24, 255, 65_535, -1, -25, -256]).bytes }
show('strings') { CBOR.dump(['', 'a', 'x' * 30]).bytes }
show('map') { CBOR.dump({ 'a' => [true, false, nil] }).bytes }
show('floats') { CBOR.dump([1.5, -0.0]).bytes }
show('bignum') { CBOR.dump(2**70).bytes }
show('negative bignum') { CBOR.dump(-(2**70)).bytes }
show('round trip') { CBOR.load(CBOR.dump({ 'x' => [1, 2**70, -(2**65), 'y'] })) }
show('load ints') { CBOR.load("\x18\x2a".b) }
show('load bytes') { CBOR.load("\x43\x01\x02\x03".b).bytes }
show('unpacker') do
  u = CBOR::Unpacker.new
  u.feed(CBOR.dump(1) + CBOR.dump('two'))
  r = []
  u.each { |x| r << x }
  r
end
show('packer') { CBOR::Packer.new.write([1, 'a']).to_s.bytes }
show('malformed') { CBOR.load("\xff".b) }
show('pack struct') { CBOR.dump(CBOR::Tagged.new(1, 'x')).bytes }
