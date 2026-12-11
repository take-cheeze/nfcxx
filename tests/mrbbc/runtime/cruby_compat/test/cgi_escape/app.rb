# cgi's CGI::Escape (the gem's C extension cgi/escape, unmodified): escapeHTML, unescapeHTML, escape, unescape and the URI
# component forms, under CRuby and lowered
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

class CGI
  @@accept_charset = Encoding::UTF_8
end

show('escapeHTML') { CGI.escapeHTML(%q{<a href="x?a=1&b='2'">t</a>}) }
show('escapeHTML plain') { s = 'plain'; r = CGI.escapeHTML(s); [r, r.equal?(s)] }
# the runtime's String#inspect escapes non-ASCII bytes as mruby's does, so a result with them is shown by its parts
show('unescapeHTML') do
  r = CGI.unescapeHTML('&lt;p&gt; &amp;amp; &quot;q&quot; &#39;s&#39; &#x41;&#66; &bogus; &#12354;')
  [r.byteslice(0, r.bytesize - 3), r.bytes.last(3), r.encoding.to_s]
end
show('escape') { CGI.escape("a b&c=d/e?f~g*h'(i)") }
show('unescape') { CGI.unescape('a+b%26c%3Dd%2Fe%3Ff') }
show('escapeURIComponent') { CGI.escapeURIComponent('a b+c') }
show('unescapeURIComponent') { CGI.unescapeURIComponent('a%20b+c') }
show('escape_uri_component') { CGI.escape_uri_component('x y') }
show('escape type') { CGI.escapeHTML(1) }
show('round trip') { s = "<&>\"' and more"; CGI.unescapeHTML(CGI.escapeHTML(s)) == s }
show('long') { CGI.escapeHTML('<>' * 100).size }
