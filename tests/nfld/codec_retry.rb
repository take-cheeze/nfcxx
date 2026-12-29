# NfldCodec.z_deflate (scripts/nfld-codec-ruby.rb) when Zlib raises BufError: a second stream gives the same bytes, and nil
# after three (compress.sh)
require "zlib"
require File.expand_path("../../scripts/nfld-codec-ruby", __dir__)
data = "abc" * 100_000
good = NfldCodec.z_deflate(data, 0, data.bytesize, 1)
$fail = 0
Zlib::Deflate.prepend(Module.new { def deflate(*) = ($fail > 0 ? ($fail -= 1; raise(Zlib::BufError, "buffer error")) : super) })
$fail = 2
abort "retry" unless NfldCodec.z_deflate(data, 0, data.bytesize, 1) == good
$fail = 3
abort "fallback" unless NfldCodec.z_deflate(data, 0, data.bytesize, 1).nil?
puts "ok"
