# NfldCodec.z_deflate (scripts/nfld-codec-ruby.rb) when CRuby's zlib raises BufError from a deflate that a signal
# interrupted, as zlib before 1.3 leaves it: closing the stream that failed raises DataError there. A link with -gz died
# of that DataError on ubuntu-22.04, where the call should have been made again. Both errors are raised here by hand, so
# the test does not need that zlib or a signal.  ruby tests/nfld/codec_retry.rb  (options.sh runs it)
require "zlib"
require_relative "../../scripts/nfld-codec-ruby"

module InterruptedDeflate
  @left = 0
  class << self
    attr_accessor :left
  end

  def deflate(*)
    return super if InterruptedDeflate.left <= 0
    InterruptedDeflate.left -= 1
    @interrupted = true
    raise Zlib::BufError, "buffer error"
  end

  def close
    raise Zlib::DataError, "data error" if @interrupted && !finished?
    super
  end
end
Zlib::Deflate.prepend(InterruptedDeflate)

data = Random.new(1).bytes(3000) + "abc" * 2000
want = NfldCodec.z_deflate(data, 10, data.bytesize, 1)
bad = []
bad << "no zlib" if want.nil?
[1, 5, 99].each do |times|
  InterruptedDeflate.left = times
  got = begin
    NfldCodec.z_deflate(data, 10, data.bytesize, 1)
  rescue Zlib::Error => e
    e.class.name
  end
  bad << "#{times} interrupted: #{got.is_a?(String) && got.bytesize > 40 ? 'other bytes' : got.inspect}" unless got == want
end
# a deflate that never succeeds is still an error, the BufError itself
InterruptedDeflate.left = 1000
last = begin
  NfldCodec.z_deflate(data, 10, data.bytesize, 1)
  "no error"
rescue Zlib::BufError
  "BufError"
rescue Zlib::Error => e
  e.class.name
end
bad << "always interrupted: #{last}" unless last == "BufError"
puts "codec retry: #{bad.empty? ? 'ok' : bad.join('; ')}"
exit(bad.empty? ? 0 : 1)
