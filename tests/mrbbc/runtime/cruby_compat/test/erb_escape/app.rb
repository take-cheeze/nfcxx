# erb's C extension (erb gem 6.0.2, ext/erb/escape/escape.c, unmodified in ext/): ERB::Escape.html_escape. run.sh builds it
# and runs this under CRuby (-rescape) and lowered by mrbbc.
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

show('markup') { ERB::Escape.html_escape("<a href='x'>Tom & \"Jerry\"</a>") }
plain = 'nothing to escape'
show('same object') { ERB::Escape.html_escape(plain).equal?(plain) }
show('copy') { ERB::Escape.html_escape('a<b').equal?('a<b') }
show('integer') { ERB::Escape.html_escape(123) }
show('symbol') { ERB::Escape.html_escape(:'<sym>') }
show('nil') { ERB::Escape.html_escape(nil) }
# compared, not inspected: mrbbc's String#inspect escapes non-ASCII bytes (as the pinned mruby does), CRuby's does not
show('utf-8') { r = ERB::Escape.html_escape("café <b>"); [r == "caf\u00e9 &lt;b&gt;", r.encoding.to_s, r.bytesize] }
show('binary') { r = ERB::Escape.html_escape('<x>'.b); [r, r.encoding.to_s] }
show('long') { ERB::Escape.html_escape('<&>' * 1000).size }
show('empty') { ERB::Escape.html_escape('') }
