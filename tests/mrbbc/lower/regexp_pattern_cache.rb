# The runtime keeps the compiled patterns by source and options (regex_compile's table), so the Regexps of one source
# share one: a literal evaluated in a loop, a pattern built again from the same strings, the same source with other
# options (another pattern), and more distinct patterns than the table keeps (those are their Regexp's own).
def count(words, pat)
  n = 0
  words.each { |w| n += 1 if w =~ pat }
  n
end

words = %w[alpha Beta gamma DELTA epsilon]
out = []
3.times { out << count(words, /^[a-z]+$/) }
3.times { |i| out << count(words, Regexp.new("^[a-z]+$", i == 1 ? Regexp::IGNORECASE : 0)) }
%w[a e a e].each { |c| out << words.count { |w| w =~ /#{c}.*#{c}/ } }
m1 = /(\w)(\w+)/.match("alpha")
m2 = /(\w)(\w+)/.match("Beta")
out << m1[2] << m2[1] << m1[1]
hits = 0
1500.times { |i| hits += 1 if "item#{i % 7}" =~ Regexp.new("item#{i}\\z") }
out << hits
a = Regexp.new("x+")
b = Regexp.new("x+")
out << (a == b) << a.equal?(b) << a.source << ("xxx" =~ b)
out
