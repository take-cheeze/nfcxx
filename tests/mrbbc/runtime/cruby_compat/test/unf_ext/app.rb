# unf_ext's UNF::Normalizer (the gem's C++ extension, unmodified; the gem's real normalization), under CRuby and lowered
require 'unf_ext'

def show(label)
  value = yield
  puts "#{label}: #{value.bytes.join(' ')} (#{value.bytesize} bytes, #{value.encoding})"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

samples = {
  'empty' => '',
  'ascii' => 'abc',
  'precomposed e-acute' => "é",
  'decomposed e-acute' => "é",
  'hangul jamo' => "각",
  'angstrom sign' => "Å",
  'halfwidth katakana' => "ｱﾞ",
  'circled digit' => "①",
  'combining reorder' => "ậ",
  'ka plus dakuten' => "が",
  'emoji' => "\u{1F600}",
}
forms = %i[nfc nfd nfkc nfkd]

n = UNF::Normalizer.new
samples.each do |name, s|
  forms.each do |f|
    show("#{name} #{f}") { n.normalize(s, f) }
  end
end

# the same normalizer and the same input many times: each result is a new String
200.times { |i| n.normalize("é#{i}", :nfc) }
show('last') { n.normalize("é199", :nfc) }
show('fresh normalizer') { UNF::Normalizer.new.normalize("é", :nfd) }

show('unknown form') { n.normalize('x', :nfck) }
show('nul byte') { n.normalize("a\0b", :nfc) }
show('not a string') { n.normalize(1, :nfc) }
show('not a symbol') { n.normalize('nfc', 'nfc') }
show('one argument') { n.normalize('x') }
