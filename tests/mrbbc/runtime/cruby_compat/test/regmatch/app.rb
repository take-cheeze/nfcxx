# The program side of the regmatch test: a C extension parses the way date's date_parse.c does: the pattern of the EU
# format matches the source, the match's span is replaced with []= and the callback reads the groups (rb_reg_nth_match)
# and the month's bytes (RSTRING_PTR) after more calls. run.sh runs it under CRuby with the extension built by mkmf, and
# lowered by mrbbc with the extension built against the layer; the outputs must be the same. CRuby loads the extension
# with -rregmatch.

def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

ABBR = 'jan|feb|mar|apr|may|jun|jul|aug|sep|oct|nov|dec'
EU = /('?\d+)[^-\d\s]*\s*(#{ABBR})[^-\d\s']*(?:\s*(?:(c(?:e|\.e\.)|b(?:ce|\.c\.e\.)|a(?:d|\.d\.)|b(?:c|\.c\.))?\s*('?-?\d+(?:(?:st|nd|rd|th)\b)?)))?/i

show('eu') { Rm.subx(+'3 Feb 2001', EU) }
show('eu day') { Rm.subx(+'12 Dec 1975 x', EU) }
show('eu none') { Rm.subx(+'no date here', EU) }
show('loop') { 5.times.map { |i| Rm.subx(+"#{i + 1} Mar 2001", EU) } }
show('ruby side') { '3 Feb 2001'.match(EU).captures }
show('alloc dead') { Rm.alloc_dead(2) }
show('alloc dead small') { Rm.alloc_dead(5) }
show('alloc dead loop') { 4.times.map { |i| Rm.alloc_dead(2 + i) } }
show('alloc dead big') { Rm.alloc_dead(300) }
