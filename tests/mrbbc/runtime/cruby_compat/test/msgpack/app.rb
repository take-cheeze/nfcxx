# msgpack's Packer, Unpacker and Buffer (the gem's C extension, unmodified; not its Ruby part), under CRuby and lowered
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

def pack(v)
  MessagePack::Packer.new.write(v).to_s
end

def unpack(s)
  u = MessagePack::Unpacker.new
  u.feed(s)
  u.read
end

values = [nil, true, false, 0, 1, -1, 127, 128, -33, 65_535, 2**31, -(2**40), 2**64 - 1, 1.5, '', 'abc', 'x' * 40,
          [1, [2, 3]], { 'a' => 1, 'b' => [nil] }, :sym]
values.each_with_index do |v, i|
  show("pack #{i}") { pack(v).bytes }
  show("round #{i}") { unpack(pack(v)) }
end
show('binary') { pack("\xff\x00".b).bytes }
show('stream') do
  u = MessagePack::Unpacker.new
  u.feed(pack(1) + pack('two') + pack([3]))
  r = []
  u.each { |x| r << x }
  r
end
show('buffer') { b = MessagePack::Buffer.new; b << 'ab'; b << 'cd'; [b.size, b.read(3), b.read_all] }
show('symbolize') { u = MessagePack::Unpacker.new(symbolize_keys: true); u.feed(pack({ 'k' => 1 })); u.read }
show('ext') do
  # register_type is the gem's Ruby part; its C method takes the type, the class, the packer and unpacker procs and flags
  f = MessagePack::Factory.new
  f.send(:register_type_internal, 1, Symbol, { packer: ->(s) { s.to_s }, unpacker: ->(s) { s.to_sym } })
  pk = f.packer
  pk.write(:hello)
  s = pk.to_s
  uk = f.unpacker
  uk.feed(s)
  [s.bytes, uk.read]
end
show('ext value') { u = MessagePack::Unpacker.new(allow_unknown_ext: true); u.feed("\xd4\x05\x07".b); v = u.read; [v.class, v.type, v.payload] }
show('malformed') { unpack("\xc1".b) }
show('eof') { unpack("\x92\x01".b) }
# a topic-like hash: an integer, an array of strings, false and nil in one round trip
show('topic') do
  data = { 'topic_id' => 42, 'tags' => ['ruby', 'mruby'], 'closed' => false, 'note' => nil }
  packed = pack(data)
  back = unpack(packed)
  [packed.bytes, back, back['topic_id'], back['tags'][1], back['closed'], back['note']]
end
