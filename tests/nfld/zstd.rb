# The decompressor (scripts/nfld-zstd.rb) against the zstd tool: what the tool packs at several levels comes back, and damaged
# input is nil, not an exception.  ruby tests/nfld/zstd.rb  (options.sh runs it when there is a zstd)
require_relative "../../scripts/nfld-zstd"
require "open3"

here = File.expand_path("../..", __dir__)
random = Random.new(1)
inputs = {
  "empty" => "", "one" => "x", "short" => "abc" * 9, "zeros" => "\0" * 400_000,
  "runs" => (0...8000).map { |i| (i % 7).chr * (i % 37) }.join, "text" => File.binread("#{here}/scripts/nfld.rb"),
  "random" => random.bytes(150_000), "skew" => Array.new(150_000) { (random.rand * random.rand * random.rand * 60).to_i.chr }.join,
  "binary" => File.binread("/bin/ls") + "a" * 100_000 + random.bytes(5000) + File.binread("/bin/ls"),
}
(1..8).each { |i| inputs["words #{i}"] = Array.new(random.rand(1..3000)) { [(97 + random.rand(1 + 3 * i)).chr, "hello world ", "\0\0"][random.rand(3)] }.join }

def pack(text, options) = Open3.capture2("zstd -q -c #{options}", stdin_data: text, binmode: true)[0]
def unpack(packed) = Nfld::Zstd.new(packed, 0, packed.bytesize).run

count = 0
bad = []
inputs.each do |name, text|
  ["-1", "-3", "-19", "--fast=5", "--no-check", "-19 --zstd=wlog=12"].each do |options|
    count += 1
    bad << "#{name} #{options}" unless unpack(pack(text, options)) == text.b
  end
  count += 1
  bad << "#{name}, two frames" unless unpack(pack(text, "-3") * 2) == (text * 2).b
end
full = pack(inputs["text"], "-19")
300.times do |i|
  packed = full.dup
  if i.even?
    packed = packed.byteslice(0, random.rand(packed.bytesize))
  else
    4.times { packed.setbyte(random.rand(packed.bytesize), random.rand(256)) }
  end
  begin
    unpack(packed)
  rescue StandardError => e
    bad << "damaged input #{i}: #{e.class}: #{e.message}"
    break
  end
end
puts bad.first(5)
puts "zstd: #{count} round trips, #{bad.size} bad"
exit(bad.empty? ? 0 : 1)
