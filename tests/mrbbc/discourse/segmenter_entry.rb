# Entry point for tests/bc2cpp/mrbbc_discourse_segmenter.rb: TinyJapaneseSegmenter.segment of each argument ('-nil' for nil),
# the words joined by '|' and counted, so an empty word or a nil shows.
ARGV.each do |text|
  words = TinyJapaneseSegmenter.segment(text == '-nil' ? nil : text)
  puts "#{words.size}:#{words.join('|')}"
end
