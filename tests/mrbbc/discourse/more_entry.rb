# Entry point for tests/bc2cpp/mrbbc_discourse_more.rb: exercises MobileDetection, HttpUserAgentEncoder and
# MarkdownLinker from pinned Discourse lib/*.rb files.
mode = ARGV[0]
case mode
when 'mobile'
  ua = ARGV[1]
  puts "mobile=#{MobileDetection.mobile_device?(ua) ? true : false} modern=#{MobileDetection.modern_mobile_device?(ua)}"
when 'ua_nil'
  puts HttpUserAgentEncoder.ensure_utf8(nil).bytes.join(',')
when 'ua_utf8'
  s = ARGV[1].dup
  res = HttpUserAgentEncoder.ensure_utf8(s)
  puts "#{res.encoding.name}:#{res.bytes.join(',')}"
when 'ua_bin'
  s = +"Mozilla/\xFF\xFE/5.0"
  s.force_encoding(Encoding::BINARY)
  res = HttpUserAgentEncoder.ensure_utf8(s)
  puts "#{res.encoding.name}:#{res.bytes.join(',')}"
when 'ua_ascii'
  s = +"Safari/17"
  s.force_encoding(Encoding::US_ASCII)
  res = HttpUserAgentEncoder.ensure_utf8(s)
  puts "#{res.encoding.name}:#{res.bytes.join(',')}"
when 'linker'
  linker = MarkdownLinker.new(ARGV[1])
  out = []
  ARGV[2..].each do |pair|
    if pair == '__REFS__'
      out << "REFS:\n#{linker.references}"
    else
      title, url = pair.split('|', 2)
      out << linker.create(title, url)
    end
  end
  puts out.join("\n")
end
