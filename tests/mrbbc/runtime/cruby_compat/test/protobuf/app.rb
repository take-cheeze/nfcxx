# google-protobuf's C half (upb): a file descriptor, messages, repeated fields, maps, oneofs, enums, the binary and JSON forms.
# The gem's Ruby half that the extension reads at load is here (google/protobuf.rb and internal/object_cache.rb)
module Google
  module Protobuf
    class Error < StandardError; end
    class ParseError < Error; end
    class TypeError < ::TypeError; end
    module Internal
      class ObjectCache
        def initialize
          # (the closed world's prelude has a WeakMap of strong references; this test runs without it)
          @map = defined?(ObjectSpace::WeakMap) ? ObjectSpace::WeakMap.new : {}
          @mutex = Mutex.new
        end

        def get(key) = @map[key]
        def try_add(key, value) = @map[key] || @mutex.synchronize { @map[key] ||= value }
      end
    end
    class RepeatedField; end
    module MessageExts
      def self.included(klass) = klass.extend(ClassMethods)
      def to_json(options = {}) = self.class.encode_json(self, options)
      def to_proto(options = {}) = self.class.encode(self, options)
      module ClassMethods
      end
    end
  end
end
require 'protobuf_c'

DESCRIPTOR = ["0a0a73686f702e70726f746f120473686f7022760a044974656d120e0a0269641801200128035202696412140a057469746c65180220012809520574" \
              "69746c6512140a0570726963651803200128015205707269636512120a046461746118042001280c520464617461121e0a046b696e6418052001280e" \
              "320a2e73686f702e4b696e6452046b696e642280020a054f7264657212200a056974656d7318012003280b320a2e73686f702e4974656d5205697465" \
              "6d7312140a05636f6465731802200328055205636f646573122f0a06636f756e747318032003280b32172e73686f702e4f726465722e436f756e7473" \
              "456e7472795206636f756e747312140a0463617264180420012809480052046361726412140a0463617368180520012808480052046361736812200a" \
              "05666972737418062001280b320a2e73686f702e4974656d520566697273741a390a0b436f756e7473456e74727912100a036b657918012001280952" \
              "036b657912140a0576616c7565180220012805520576616c75653a02380142050a037061792a240a044b696e6412080a044e4f4e45100012080a0442" \
              "4f4f4b100112080a04544f4f4c1002620670726f746f33"].pack("H*")

def show(what)
  puts "#{what}: #{yield.inspect}"
rescue StandardError => e
  puts "#{what}: #{e.class}: #{e.message}"
end

pool = Google::Protobuf::DescriptorPool.generated_pool
pool.add_serialized_file(DESCRIPTOR)
Item = pool.lookup('shop.Item').msgclass
Order = pool.lookup('shop.Order').msgclass
Kind = pool.lookup('shop.Kind').enummodule

show('names') { found = []; Order.descriptor.each { |f| found << f.name }; [Item.name, Item.descriptor.name, found, Kind::TOOL, Kind.lookup(1), Kind.resolve(:BOOK)] }
show('same class') { pool.lookup('shop.Item').msgclass.equal?(Item) }
item = Item.new(id: 7, title: 'saw', price: 2.5, kind: :TOOL)
show('fields') { [item.id, item.title, item.price, item.data, item.kind, item['title']] }
item.title = 'hammer'
item.data = "\x00\xff".b
show('set') { [item.title, item.data.bytes, item.to_h.keys] }
show('unknown field') { item.nope }
show('wrong type') { item.id = 'x' }
bytes = Item.encode(item)
show('encode') { bytes.unpack1('H*') }
back = Item.decode(bytes)
show('decode') { [back == item, back.equal?(item), back.title.encoding, back.title.frozen?] }
show('bad bytes') { Item.decode("\xff\xff".b) }

order = Order.new(items: [item, Item.new(id: 8)], codes: [3, 1, 2], counts: { 'a' => 1, 'b' => 2 }, card: 'visa')
show('repeated') { [order.codes.class, order.codes.length, order.codes[1], order.codes.to_ary, order.items.length, order.items[0].title] }
order.codes << 9
order.codes.push(10)
show('push') { order.codes.to_ary }
show('each') { sum = 0; order.codes.each { |n| sum += n }; sum }
show('map') { [order.counts['a'], order.counts.length, order.counts.keys.sort, order.counts.has_key?('z'), order.counts.to_h.sort] }
order.counts['c'] = 3
order.counts.delete('a')
show('map set') { order.counts.to_h.sort }
order.counts.delete('b') # (a map's order is not fixed: the JSON below has one entry)
show('oneof') { [order.pay, order.card, order.cash, order.has_card?] }
order.cash = true
show('oneof set') { [order.pay, order.card, order.has_card?] }
show('no message') { [order.first, order.has_first?] }
copy = order.dup
copy.codes << 1
show('dup') { [copy == order, copy.codes.length, order.codes.length] }
deep = Google::Protobuf.deep_copy(order)
deep.items[0].title = 'other'
show('deep copy') { [deep == order, order.items[0].title] }
show('round trip') { Order.decode(Order.encode(order)) == order }
json = Order.encode_json(order)
show('json') { json }
show('from json') { Order.decode_json(json) == order }
show('bad json') { Order.decode_json('{"nope": 1}') }
show('inspect') { Item.new(id: 1, kind: 1).inspect }
show('frozen') { item.freeze; item.id = 1 }
# the cache of wrappers is weak: many messages made and dropped
total = 0
2000.times { |i| total += Item.decode(Item.encode(Item.new(id: i, title: 'n' * (i % 7)))).id }
show('many') { [total, item.title] }
