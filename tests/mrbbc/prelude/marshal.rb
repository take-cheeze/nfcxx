# Marshal of the prelude: the bytes of CRuby's marshal.c for every type that a closed program dumps, what a load gives back, and the errors
require "stringio"
def dump(label, object)
  bytes = Marshal.dump(object)
  puts "#{label}: #{bytes.inspect}"
  Marshal.load(bytes)
rescue ArgumentError, TypeError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

def both(label, object) = puts("  #{dump(label, object).inspect}")

# (the native inspect escapes text that is not ASCII)
def text(value) = Array === value ? value.map { |x| text(x) } : [value.class, value.to_s.bytes, value.to_s.encoding.to_s]

s = "a"
b = 2**70
both :integers, [0, 1, -1, 122, 123, -123, -124, 255, 256, -256, -257, 65_535, 65_536, 2**24, 2**30 - 1, 2**30, -2**30, -2**30 - 1, 2**40, 2**62]
both :bignums, [s, 2**40, s, b, b, -b, s]
both :floats, [1.0, 1e5, 123.456, 1e-5, 0.001, 0.0001, -0.0, 1e100, Float::INFINITY, -Float::INFINITY, 12_345_678_901_234_567_890.0, 1.5e-10]
both :nan, Float::NAN
p text(dump(:symbols, [:é, :é, :a, :a, :"b c"]))
p text(dump(:strings, ["é", "é".b, "a".dup.force_encoding("US-ASCII"), "", "\x00\xff".b]))
dump(:regexps, [/a/, /é/i, /a/mx]).each { |r| p r.source.bytes, r.options & 7 }
both :ranges, [1..3, "a"...nil, nil..2]
p Range.new(1, 3), Range.new("a", "c", true), Range.new(nil, 2)
begin
  Range.new(1, "a")
rescue ArgumentError => e
  p e.message
end
both :numbers, [Rational(1, 2), Complex(1, 2)]
both :set, Set[1, "x", nil]
both :hashes, [{ a: 1, "b" => [nil, true, false] }, Hash.new(3), {}]
both :classes, [String, Kernel, Process::Status, Comparable]

Pair = Struct.new(:a, :b)
Point = Data.define(:x, :y)
class Holder
  attr_accessor :a, :b

  def initialize(a, b)
    @a = a
    @b = b
  end
end
class Text < String; end
class List < Array; end
class Table < Hash; end
module Outer
  class Inner; end
end

both :structs, [Pair.new(1, "x"), Point.new(x: 1, y: :z)]
class Counted < Struct.new(:n)
  def initialize(n)
    super
    @seen = n + 1
  end
end
dump(:struct_with_a_variable, Counted.new(3)).then { |c| p c, c.instance_variables, c.instance_variable_get(:@seen) }
h = dump(:object, Holder.new([1, s], { k: s }))
p h.a, h.b, h.a[1].equal?(h.b.values[0]), h.class
dump(:nested, Outer::Inner.new).then { |o| p o.class }
loop_ = []
loop_ << loop_ << { me: loop_ }
back = dump(:cycle, loop_)
p back[0].equal?(back), back[1][:me].equal?(back)
list = List.new([1, 2])
list.instance_variable_set(:@q, 1)
dump(:subclasses, [Text.new("e"), list, Table.new.merge!(1 => 2)]).each { |x| p x.class, x, x.instance_variables }
p(dump(:identity, { a: 1 }.compare_by_identity).compare_by_identity?)
dump(:exception, ArgumentError.new("boom")).then { |e| p e.class, e.message, e.backtrace }

times = [Time.at(0).utc, Time.at(0, 123_456_789, :nsec).utc, Time.at(1_700_000_000, 5, in: "+09:00"), Time.at(1_700_000_000, 100, :nsec).utc]
dump(:times, times).each_with_index { |t, i| p t, t.nsec, t.utc?, t.utc_offset, t == times[i] }

class Own
  attr_reader :got

  def initialize(got) = @got = got
  def marshal_dump = [@got, self]
  def marshal_load(array) = @got = array[0]
end
class Old
  attr_reader :got

  def initialize(got) = @got = got
  def _dump(_limit) = @got
  def self._load(text) = new(text)
end
own = Own.new("x")
old = Old.new("é")
got = dump(:hooks, [own, own, old, old, Old.new("\xff".b)])
p text(got.map(&:got)), got[0].equal?(got[1]), got[2].equal?(got[3])
module Extra
  def extra = 1
end
p dump(:extended, Holder.new(1, 2).extend(Extra)).extra
one = Object.new
def one.x = 1
dump(:singleton, one)
dump(:proc, proc {})
dump(:method, method(:dump))
dump(:mutex, Mutex.new)
dump(:default_proc, Hash.new { 1 })
dump(:match, "a".match(/a/))

seen = []
p Marshal.load(Marshal.dump([1, "a", { b: 2.5 }]), proc { |x| seen << x.inspect; x.is_a?(Integer) ? x + 1 : x }), seen
frozen = Marshal.load(Marshal.dump(["a", { "b" => [] }]), freeze: true)
p frozen.frozen?, frozen[0].frozen?, frozen[1].frozen?, frozen[1]["b"].frozen?
io = StringIO.new("".b)
Marshal.dump([1, 2], io)
Marshal.dump(:next, io)
io.rewind
p Marshal.load(io), Marshal.load(io)
p Marshal.dump([[1]], 3)
[-> { Marshal.dump([[1]], 1) }, -> { Marshal.load("") }, -> { Marshal.load("\x04\b\"") }, -> { Marshal.load("\x04\bq") }, -> { Marshal.load("\x04\bo:\bFoo\x00") },
 -> { Marshal.load("\x03\x00i\x00") }, -> { Marshal.load(3) }, -> { Marshal.load("\x04\bu:\x0bObject\x06a") }, -> { Marshal.load("\x04\bU:\x0bObject\x06a") }].each do |f|
  f.call
rescue ArgumentError, TypeError => e
  puts "#{e.class}: #{e.message}"
end
